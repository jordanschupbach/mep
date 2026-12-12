// Port of acorn 8.15.0 (MIT): the RegExp literal validator (regexp.js and
// unicode-property-data.js). Integer values are doubles where acorn's
// numbers can grow past 2^31 (decimal and hex digit runs).

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "js_parse_parser.h"

static const char kScriptValuesAddedInUnicode[] =
    "Gara Garay Gukh Gurung_Khema Hrkt Katakana_Or_Hiragana Kawi Kirat_Rai Krai Nag_Mundari Nagm Ol_Onal Onao Sunu "
    "Sunuwar Todhri Todr Tulu_Tigalari Tutg Unknown Zzzz";

static const char kEcma9BinaryProperties[] =
    "ASCII ASCII_Hex_Digit AHex Alphabetic Alpha Any Assigned Bidi_Control Bidi_C Bidi_Mirrored Bidi_M Case_Ignorable "
    "CI Cased Changes_When_Casefolded CWCF Changes_When_Casemapped CWCM Changes_When_Lowercased CWL "
    "Changes_When_NFKC_Casefolded CWKCF Changes_When_Titlecased CWT Changes_When_Uppercased CWU Dash "
    "Default_Ignorable_Code_Point DI Deprecated Dep Diacritic Dia Emoji Emoji_Component Emoji_Modifier "
    "Emoji_Modifier_Base Emoji_Presentation Extender Ext Grapheme_Base Gr_Base Grapheme_Extend Gr_Ext Hex_Digit Hex "
    "IDS_Binary_Operator IDSB IDS_Trinary_Operator IDST ID_Continue IDC ID_Start IDS Ideographic Ideo Join_Control "
    "Join_C Logical_Order_Exception LOE Lowercase Lower Math Noncharacter_Code_Point NChar Pattern_Syntax Pat_Syn "
    "Pattern_White_Space Pat_WS Quotation_Mark QMark Radical Regional_Indicator RI Sentence_Terminal STerm Soft_Dotted "
    "SD Terminal_Punctuation Term Unified_Ideograph UIdeo Uppercase Upper Variation_Selector VS White_Space space "
    "XID_Continue XIDC XID_Start XIDS";
static const char kEcma10BinaryAdded[] = "Extended_Pictographic";
static const char kEcma12BinaryAdded[] = "EBase EComp EMod EPres ExtPict";

static const char kEcma14BinaryPropertiesOfStrings[] =
    "Basic_Emoji Emoji_Keycap_Sequence RGI_Emoji_Modifier_Sequence RGI_Emoji_Flag_Sequence RGI_Emoji_Tag_Sequence "
    "RGI_Emoji_ZWJ_Sequence RGI_Emoji";

static const char kGeneralCategoryValues[] =
    "Cased_Letter LC Close_Punctuation Pe Connector_Punctuation Pc Control Cc cntrl Currency_Symbol Sc "
    "Dash_Punctuation Pd Decimal_Number Nd digit Enclosing_Mark Me Final_Punctuation Pf Format Cf Initial_Punctuation "
    "Pi Letter L Letter_Number Nl Line_Separator Zl Lowercase_Letter Ll Mark M Combining_Mark Math_Symbol Sm "
    "Modifier_Letter Lm Modifier_Symbol Sk Nonspacing_Mark Mn Number N Open_Punctuation Ps Other C Other_Letter Lo "
    "Other_Number No Other_Punctuation Po Other_Symbol So Paragraph_Separator Zp Private_Use Co Punctuation P punct "
    "Separator Z Space_Separator Zs Spacing_Mark Mc Surrogate Cs Symbol S Titlecase_Letter Lt Unassigned Cn "
    "Uppercase_Letter Lu";

static const char kEcma9ScriptValues[] =
    "Adlam Adlm Ahom Anatolian_Hieroglyphs Hluw Arabic Arab Armenian Armn Avestan Avst Balinese Bali Bamum Bamu "
    "Bassa_Vah Bass Batak Batk Bengali Beng Bhaiksuki Bhks Bopomofo Bopo Brahmi Brah Braille Brai Buginese Bugi Buhid "
    "Buhd Canadian_Aboriginal Cans Carian Cari Caucasian_Albanian Aghb Chakma Cakm Cham Cham Cherokee Cher Common Zyyy "
    "Coptic Copt Qaac Cuneiform Xsux Cypriot Cprt Cyrillic Cyrl Deseret Dsrt Devanagari Deva Duployan Dupl "
    "Egyptian_Hieroglyphs Egyp Elbasan Elba Ethiopic Ethi Georgian Geor Glagolitic Glag Gothic Goth Grantha Gran Greek "
    "Grek Gujarati Gujr Gurmukhi Guru Han Hani Hangul Hang Hanunoo Hano Hatran Hatr Hebrew Hebr Hiragana Hira "
    "Imperial_Aramaic Armi Inherited Zinh Qaai Inscriptional_Pahlavi Phli Inscriptional_Parthian Prti Javanese Java "
    "Kaithi Kthi Kannada Knda Katakana Kana Kayah_Li Kali Kharoshthi Khar Khmer Khmr Khojki Khoj Khudawadi Sind Lao "
    "Laoo Latin Latn Lepcha Lepc Limbu Limb Linear_A Lina Linear_B Linb Lisu Lisu Lycian Lyci Lydian Lydi Mahajani "
    "Mahj Malayalam Mlym Mandaic Mand Manichaean Mani Marchen Marc Masaram_Gondi Gonm Meetei_Mayek Mtei Mende_Kikakui "
    "Mend Meroitic_Cursive Merc Meroitic_Hieroglyphs Mero Miao Plrd Modi Mongolian Mong Mro Mroo Multani Mult Myanmar "
    "Mymr Nabataean Nbat New_Tai_Lue Talu Newa Newa Nko Nkoo Nushu Nshu Ogham Ogam Ol_Chiki Olck Old_Hungarian Hung "
    "Old_Italic Ital Old_North_Arabian Narb Old_Permic Perm Old_Persian Xpeo Old_South_Arabian Sarb Old_Turkic Orkh "
    "Oriya Orya Osage Osge Osmanya Osma Pahawh_Hmong Hmng Palmyrene Palm Pau_Cin_Hau Pauc Phags_Pa Phag Phoenician "
    "Phnx Psalter_Pahlavi Phlp Rejang Rjng Runic Runr Samaritan Samr Saurashtra Saur Sharada Shrd Shavian Shaw Siddham "
    "Sidd SignWriting Sgnw Sinhala Sinh Sora_Sompeng Sora Soyombo Soyo Sundanese Sund Syloti_Nagri Sylo Syriac Syrc "
    "Tagalog Tglg Tagbanwa Tagb Tai_Le Tale Tai_Tham Lana Tai_Viet Tavt Takri Takr Tamil Taml Tangut Tang Telugu Telu "
    "Thaana Thaa Thai Thai Tibetan Tibt Tifinagh Tfng Tirhuta Tirh Ugaritic Ugar Vai Vaii Warang_Citi Wara Yi Yiii "
    "Zanabazar_Square Zanb";
static const char kEcma10ScriptAdded[] =
    "Dogra Dogr Gunjala_Gondi Gong Hanifi_Rohingya Rohg Makasar Maka Medefaidrin Medf Old_Sogdian Sogo Sogdian Sogd";
static const char kEcma11ScriptAdded[] = "Elymaic Elym Nandinagari Nand Nyiakeng_Puachue_Hmong Hmnp Wancho Wcho";
static const char kEcma12ScriptAdded[] = "Chorasmian Chrs Diak Dives_Akuru Khitan_Small_Script Kits Yezi Yezidi";
static const char kEcma13ScriptAdded[] = "Cypro_Minoan Cpmn Old_Uyghur Ougr Tangsa Tnsa Toto Vithkuqi Vith";

// `w` is one of the space-separated words of `words` (the C++ built word
// sets from these lists; membership is all it asked of them).
static bool InWords(const char *words, StrView w) {
    const char *s = words;
    while (*s) {
        const char *e = strchr(s, ' ');
        if (!e) e = s + strlen(s);
        size_t n = (size_t)(e - s);
        if (n > 0 && n == w.len && memcmp(s, w.ptr, n) == 0) return true;
        s = *e ? e + 1 : e;
    }
    return false;
}

// The UnicodeData sets for an ecmaVersion clamped to 9..14 (DataFor).
static bool InBinary(int v, StrView w) {
    return InWords(kEcma9BinaryProperties, w) || (v >= 10 && InWords(kEcma10BinaryAdded, w)) ||
           (v >= 12 && InWords(kEcma12BinaryAdded, w)) || InWords(kGeneralCategoryValues, w);
}
static bool InBinaryOfStrings(int v, StrView w) { return v >= 14 && InWords(kEcma14BinaryPropertiesOfStrings, w); }
static bool InGeneralCategory(StrView w) { return InWords(kGeneralCategoryValues, w); }
static bool InScript(int v, StrView w) {
    return InWords(kEcma9ScriptValues, w) || (v >= 10 && InWords(kEcma10ScriptAdded, w)) ||
           (v >= 11 && InWords(kEcma11ScriptAdded, w)) || (v >= 12 && InWords(kEcma12ScriptAdded, w)) ||
           (v >= 13 && InWords(kEcma13ScriptAdded, w)) || (v >= 14 && InWords(kScriptValuesAddedInUnicode, w));
}

// acorn's codePointToString, appended to a UTF-16 string.
static void AppendCodePoint(JspU16Buf *s, double code) {
    if (code <= 0xFFFF) {
        jsp_u16_push(s, (uint16_t)((int)code & 0xFFFF));
        return;
    }
    int c = (int)code - 0x10000;
    jsp_u16_push(s, (uint16_t)((c >> 10) + 0xD800));
    jsp_u16_push(s, (uint16_t)((c & 1023) + 0xDC00));
}

static bool IsSyntaxCharacter(int ch) {
    return ch == 0x24 || (ch >= 0x28 && ch <= 0x2B) || ch == 0x2E || ch == 0x3F || (ch >= 0x5B && ch <= 0x5E) ||
           (ch >= 0x7B && ch <= 0x7D);
}
static bool IsRegularExpressionModifier(int ch) { return ch == 0x69 || ch == 0x6d || ch == 0x73; }
static bool IsRegExpIdentifierStart(int ch) { return js_is_identifier_start(ch, true) || ch == 0x24 || ch == 0x5F; }
static bool IsRegExpIdentifierPart(int ch) {
    return js_is_identifier_char(ch, true) || ch == 0x24 || ch == 0x5F || ch == 0x200C || ch == 0x200D;
}
static bool IsControlLetter(int ch) { return (ch >= 0x41 && ch <= 0x5A) || (ch >= 0x61 && ch <= 0x7A); }
static bool IsDecimalDigit(int ch) { return ch >= 0x30 && ch <= 0x39; }
static bool IsHexDigit(int ch) {
    return (ch >= 0x30 && ch <= 0x39) || (ch >= 0x41 && ch <= 0x46) || (ch >= 0x61 && ch <= 0x66);
}
static int HexToInt(int ch) {
    if (ch >= 0x41 && ch <= 0x46) return 10 + (ch - 0x41);
    if (ch >= 0x61 && ch <= 0x66) return 10 + (ch - 0x61);
    return ch - 0x30;
}
static bool IsOctalDigit(int ch) { return ch >= 0x30 && ch <= 0x37; }
static bool IsCharacterClassEscape(int ch) {
    return ch == 0x64 || ch == 0x44 || ch == 0x73 || ch == 0x53 || ch == 0x77 || ch == 0x57;
}
static bool IsUnicodePropertyNameCharacter(int ch) { return IsControlLetter(ch) || ch == 0x5F; }
static bool IsUnicodePropertyValueCharacter(int ch) { return IsUnicodePropertyNameCharacter(ch) || IsDecimalDigit(ch); }
static bool IsClassSetReservedDoublePunctuatorCharacter(int ch) {
    return ch == 0x21 || (ch >= 0x23 && ch <= 0x26) || (ch >= 0x2A && ch <= 0x2C) || ch == 0x2E ||
           (ch >= 0x3A && ch <= 0x40) || ch == 0x5E || ch == 0x60 || ch == 0x7E;
}
static bool IsClassSetSyntaxCharacter(int ch) {
    return ch == 0x28 || ch == 0x29 || ch == 0x2D || ch == 0x2F || (ch >= 0x5B && ch <= 0x5D) ||
           (ch >= 0x7B && ch <= 0x7D);
}
static bool IsClassSetReservedPunctuator(int ch) {
    return ch == 0x21 || ch == 0x23 || ch == 0x25 || ch == 0x26 || ch == 0x2C || ch == 0x2D ||
           (ch >= 0x3A && ch <= 0x3E) || ch == 0x40 || ch == 0x60 || ch == 0x7E;
}

enum { CharSetNone = 0, CharSetOk = 1, CharSetString = 2 };

typedef struct BranchID BranchID;
struct BranchID {
    BranchID *parent;
    BranchID *base;
};

static bool BranchSeparatedFrom(BranchID *self0, BranchID *alt) {
    for (BranchID *self = self0; self; self = self->parent)
        for (BranchID *other = alt; other; other = other->parent)
            if (self->base == other->base && self != other) return true;
    return false;
}

// One groupNames entry (the C++ unordered_map<u16string, vector<BranchID*>>;
// only lookups and emptiness were ever asked of it, so a list does).
typedef struct RxGroup {
    JspU16View name;
    ARRAY(BranchID *) branches;
} RxGroup;

// RegexpParser. Its heap state is freed by rx_free: on the normal path, or
// (as the C++ destructor did) by the unwind handler when a SyntaxErr
// leaves jsp_validateRegExpFlagsAndPattern.
typedef struct RegexpParser {
    JspUnwind u;  // first: the unwind handler frees the rest
    JsParser *p;
    int ecmaVersion;
    int unicodeVersion;  // DataFor's v: ecmaVersion clamped to 9..14
    JspU16View source;
    JspU16View flags;
    int start;
    bool switchU, switchV, switchN;
    int pos;
    double lastIntValue;
    JspU16Buf lastStringValue;
    bool lastAssertionIsQuantifiable;
    int numCapturingParens;
    double maxBackReference;
    ARRAY(RxGroup) groupNames;
    ARRAY(JspU16View) backReferenceNames;
    BranchID *branchID;
    Arena mem;  // branches and name copies
    int depth;
    Str name8, value8;  // eatUnicodePropertyValueExpression's WTF-8 copies
} RegexpParser;

static void rx_clear_groups(RegexpParser *r) {
    for (size_t i = 0; i < r->groupNames.len; i++) array_free(&r->groupNames.items[i].branches);
    r->groupNames.len = 0;
}

static void rx_free(RegexpParser *r) {
    rx_clear_groups(r);
    array_free(&r->groupNames);
    array_free(&r->backReferenceNames);
    free(r->lastStringValue.items);
    r->lastStringValue.items = NULL;
    r->lastStringValue.len = r->lastStringValue.cap = 0;
    arena_free(&r->mem);
    str_free(&r->name8);
    str_free(&r->value8);
}

static void rx_unwind(JsParser *p, JspUnwind *self) {
    (void)p;
    rx_free((RegexpParser *)(void *)self);
}

static BranchID *NewBranch(RegexpParser *r, BranchID *parent, BranchID *base) {
    BranchID *b = (BranchID *)arena_alloc(&r->mem, sizeof *b);
    b->parent = parent;
    b->base = base ? base : b;
    return b;
}

static JspU16View rx_dup(RegexpParser *r, const JspU16Buf *b) {
    JspU16View v;
    v.len = b->len;
    if (b->len) {
        uint16_t *c = (uint16_t *)arena_alloc(&r->mem, b->len * sizeof *c);
        memcpy(c, b->items, b->len * sizeof *c);
        v.ptr = c;
    } else {
        v.ptr = NULL;
    }
    return v;
}

static bool u16_eq(JspU16View a, const uint16_t *b, size_t n) {
    return a.len == n && (n == 0 || memcmp(a.ptr, b, n * sizeof *b) == 0);
}

static RxGroup *rx_find_group(RegexpParser *r, const JspU16Buf *name) {
    for (size_t i = 0; i < r->groupNames.len; i++)
        if (u16_eq(r->groupNames.items[i].name, name->items, name->len)) return &r->groupNames.items[i];
    return NULL;
}

// groupNames[name]: the entry, created if missing.
static RxGroup *rx_group(RegexpParser *r, const JspU16Buf *name) {
    RxGroup *g = rx_find_group(r, name);
    if (g) return g;
    RxGroup ng;
    memset(&ng, 0, sizeof ng);
    ng.name = rx_dup(r, name);
    array_push(&r->groupNames, ng);
    return &array_last(&r->groupNames);
}

static void rx_reset(RegexpParser *r, int s, JspU16View pattern, JspU16View f) {
    bool unicodeSets = false, unicode = false;
    for (size_t i = 0; i < f.len; i++) {
        if (f.ptr[i] == 'v') unicodeSets = true;
        if (f.ptr[i] == 'u') unicode = true;
    }
    r->start = s;
    r->source = pattern;
    r->flags = f;
    if (unicodeSets && r->ecmaVersion >= 15) {
        r->switchU = r->switchV = r->switchN = true;
    } else {
        r->switchU = unicode && r->ecmaVersion >= 6;
        r->switchV = false;
        r->switchN = unicode && r->ecmaVersion >= 9;
    }
}

// The C++ Abort: a recorded (recoverable) error ends the validation.
JSP_NORETURN static void rx_raise(RegexpParser *r, const char *message) {
    JsParser *p = r->p;
    Str src = STR_INIT;
    jsp_to_wtf8(&src, r->source);
    StrView srcv = jsp_tmp_str(p, str_view(&src));
    str_free(&src);
    StrView m = jsp_cat(p, 4, SV_LIT("Invalid regular expression: /"), srcv, SV_LIT("/: "), sv_from_cstr(message));
    JSP_V(p, raiseRecoverable)(p, r->start, m);
    JspErr e;
    e.message = sv_make("", 0);
    e.pos = r->start;
    e.raisedAt = p->pos;
    jsp_throw(p, JSP_EXC_REGEXP_ABORT, &e);
}

static int rx_len(const RegexpParser *r) { return (int)r->source.len; }
static int rx_cu(const RegexpParser *r, int i) { return r->source.ptr[(size_t)i]; }

static int rx_at(const RegexpParser *r, int i, bool forceU) {
    int l = rx_len(r);
    if (i >= l) return -1;
    int c = rx_cu(r, i);
    if (!(forceU || r->switchU) || c <= 0xD7FF || c >= 0xE000 || i + 1 >= l) return c;
    int nx = rx_cu(r, i + 1);
    return nx >= 0xDC00 && nx <= 0xDFFF ? (c << 10) + nx - 0x35FDC00 : c;
}
static int rx_nextIndex(const RegexpParser *r, int i, bool forceU) {
    int l = rx_len(r);
    if (i >= l) return l;
    int c = rx_cu(r, i), nx;
    if (!(forceU || r->switchU) || c <= 0xD7FF || c >= 0xE000 || i + 1 >= l || (nx = rx_cu(r, i + 1)) < 0xDC00 ||
        nx > 0xDFFF)
        return i + 1;
    return i + 2;
}
static int rx_current(const RegexpParser *r, bool forceU) { return rx_at(r, r->pos, forceU); }
static int rx_lookahead(const RegexpParser *r, bool forceU) { return rx_at(r, rx_nextIndex(r, r->pos, forceU), forceU); }
static void rx_advance(RegexpParser *r, bool forceU) { r->pos = rx_nextIndex(r, r->pos, forceU); }
static bool rx_eat(RegexpParser *r, int ch, bool forceU) {
    if (rx_current(r, forceU) == ch) {
        rx_advance(r, forceU);
        return true;
    }
    return false;
}
#define current(r) rx_current((r), false)
#define advance(r) rx_advance((r), false)
#define eat(r, ch) rx_eat((r), (ch), false)

static bool eatChars(RegexpParser *r, int a, int b) {
    int q = r->pos;
    const int chs[2] = {a, b};
    for (int k = 0; k < 2; k++) {
        int ch = chs[k];
        int c = rx_at(r, q, false);
        if (c == -1 || c != ch) return false;
        q = rx_nextIndex(r, q, false);
    }
    r->pos = q;
    return true;
}

// Depth: past 1500 nested groups/classes, a SyntaxErr. (The C++ guard's
// destructor also ran when that error unwound, but the validator's state
// is dead by then, so only the normal path decrements.)
static void depth_enter(RegexpParser *r) {
    if (++r->depth > 1500) {
        --r->depth;
        jsp_raise(r->p, r->start, SV_LIT("Too deeply nested"));
    }
}
static void depth_leave(RegexpParser *r) { --r->depth; }

static void validateFlags(RegexpParser *r) {
    char validFlags[16] = "gim";
    if (r->ecmaVersion >= 6) strcat(validFlags, "uy");
    if (r->ecmaVersion >= 9) strcat(validFlags, "s");
    if (r->ecmaVersion >= 13) strcat(validFlags, "d");
    if (r->ecmaVersion >= 15) strcat(validFlags, "v");
    bool u = false, v = false;
    for (size_t i = 0; i < r->flags.len; ++i) {
        uint16_t flag = r->flags.ptr[i];
        if (flag == 0 || flag >= 0x80 || !strchr(validFlags, (char)flag))
            jsp_raise(r->p, r->start, SV_LIT("Invalid regular expression flag"));
        for (size_t k = i + 1; k < r->flags.len; ++k)
            if (r->flags.ptr[k] == flag) jsp_raise(r->p, r->start, SV_LIT("Duplicate regular expression flag"));
        if (flag == 'u') u = true;
        if (flag == 'v') v = true;
    }
    if (r->ecmaVersion >= 15 && u && v) jsp_raise(r->p, r->start, SV_LIT("Invalid regular expression flag"));
}

static void disjunction(RegexpParser *r);
static bool eatQuantifier(RegexpParser *r, bool noError);
static bool eatTerm(RegexpParser *r);
static bool eatAssertion(RegexpParser *r);
static bool eatAtom(RegexpParser *r);
static bool eatExtendedAtom(RegexpParser *r);
static bool eatBracedQuantifier(RegexpParser *r, bool noError);
static bool eatDecimalDigits(RegexpParser *r);
static bool eatReverseSolidusAtomEscape(RegexpParser *r);
static bool eatCharacterClass(RegexpParser *r);
static bool eatUncapturingGroup(RegexpParser *r);
static bool eatCapturingGroup(RegexpParser *r);
static bool eatAtomEscape(RegexpParser *r);
static void groupSpecifier(RegexpParser *r);
static bool eatGroupName(RegexpParser *r);
static bool eatRegExpIdentifierName(RegexpParser *r);
static bool eatRegExpUnicodeEscapeSequence(RegexpParser *r, bool forceU);
static bool eatCharacterEscape(RegexpParser *r);
static int eatCharacterClassEscape(RegexpParser *r);
static int eatUnicodePropertyValueExpression(RegexpParser *r);
static bool eatUnicodePropertyName(RegexpParser *r);
static bool eatUnicodePropertyValue(RegexpParser *r);
static int classContents(RegexpParser *r);
static bool eatClassAtom(RegexpParser *r);
static bool eatClassEscape(RegexpParser *r);
static int classSetExpression(RegexpParser *r);
static bool eatClassSetRange(RegexpParser *r);
static int eatClassSetOperand(RegexpParser *r);
static bool eatClassSetCharacter(RegexpParser *r);
static bool eatClassControlLetter(RegexpParser *r);
static bool eatHexEscapeSequence(RegexpParser *r);
static bool eatHexDigits(RegexpParser *r);
static bool eatLegacyOctalEscapeSequence(RegexpParser *r);
static bool eatOctalDigit(RegexpParser *r);
static bool eatFixedHexDigits(RegexpParser *r, int length);

static void pattern(RegexpParser *r) {
    r->pos = 0;
    r->lastIntValue = 0;
    r->lastStringValue.len = 0;
    r->lastAssertionIsQuantifiable = false;
    r->numCapturingParens = 0;
    r->maxBackReference = 0;
    rx_clear_groups(r);
    r->backReferenceNames.len = 0;
    r->branchID = NULL;
    disjunction(r);
    if (r->pos != rx_len(r)) {
        if (eat(r, 0x29)) rx_raise(r, "Unmatched ')'");
        if (eat(r, 0x5D) || eat(r, 0x7D)) rx_raise(r, "Lone quantifier brackets");
    }
    if (r->maxBackReference > r->numCapturingParens) rx_raise(r, "Invalid escape");
    for (size_t i = 0; i < r->backReferenceNames.len; i++) {
        JspU16View name = r->backReferenceNames.items[i];
        bool found = false;
        for (size_t k = 0; k < r->groupNames.len && !found; k++)
            if (u16_eq(r->groupNames.items[k].name, name.ptr, name.len)) found = true;
        if (!found) rx_raise(r, "Invalid named capture referenced");
    }
}

static void validatePattern(RegexpParser *r) {
    pattern(r);
    if (!r->switchN && r->ecmaVersion >= 9 && r->groupNames.len != 0) {
        r->switchN = true;
        pattern(r);
    }
}

static void alternative(RegexpParser *r) {
    while (r->pos < rx_len(r) && eatTerm(r)) {
    }
}

static void disjunction(RegexpParser *r) {
    depth_enter(r);
    bool trackDisjunction = r->ecmaVersion >= 16;
    if (trackDisjunction) r->branchID = NewBranch(r, r->branchID, NULL);
    alternative(r);
    while (eat(r, 0x7C)) {
        if (trackDisjunction) r->branchID = NewBranch(r, r->branchID->parent, r->branchID->base);
        alternative(r);
    }
    if (trackDisjunction) r->branchID = r->branchID->parent;
    if (eatQuantifier(r, true)) rx_raise(r, "Nothing to repeat");
    if (eat(r, 0x7B)) rx_raise(r, "Lone quantifier brackets");
    depth_leave(r);
}

static bool eatTerm(RegexpParser *r) {
    if (eatAssertion(r)) {
        if (r->lastAssertionIsQuantifiable && eatQuantifier(r, false)) {
            if (r->switchU) rx_raise(r, "Invalid quantifier");
        }
        return true;
    }
    if (r->switchU ? eatAtom(r) : eatExtendedAtom(r)) {
        eatQuantifier(r, false);
        return true;
    }
    return false;
}

static bool eatAssertion(RegexpParser *r) {
    int s = r->pos;
    r->lastAssertionIsQuantifiable = false;
    if (eat(r, 0x5E) || eat(r, 0x24)) return true;
    if (eat(r, 0x5C)) {
        if (eat(r, 0x42) || eat(r, 0x62)) return true;
        r->pos = s;
    }
    if (eat(r, 0x28) && eat(r, 0x3F)) {
        bool lookbehind = false;
        if (r->ecmaVersion >= 9) lookbehind = eat(r, 0x3C);
        if (eat(r, 0x3D) || eat(r, 0x21)) {
            disjunction(r);
            if (!eat(r, 0x29)) rx_raise(r, "Unterminated group");
            r->lastAssertionIsQuantifiable = !lookbehind;
            return true;
        }
    }
    r->pos = s;
    return false;
}

static bool eatQuantifierPrefix(RegexpParser *r, bool noError) {
    return eat(r, 0x2A) || eat(r, 0x2B) || eat(r, 0x3F) || eatBracedQuantifier(r, noError);
}
static bool eatQuantifier(RegexpParser *r, bool noError) {
    if (eatQuantifierPrefix(r, noError)) {
        eat(r, 0x3F);
        return true;
    }
    return false;
}
static bool eatBracedQuantifier(RegexpParser *r, bool noError) {
    int s = r->pos;
    if (eat(r, 0x7B)) {
        double min = 0, max = -1;
        if (eatDecimalDigits(r)) {
            min = r->lastIntValue;
            if (eat(r, 0x2C) && eatDecimalDigits(r)) max = r->lastIntValue;
            if (eat(r, 0x7D)) {
                if (max != -1 && max < min && !noError) rx_raise(r, "numbers out of order in {} quantifier");
                return true;
            }
        }
        if (r->switchU && !noError) rx_raise(r, "Incomplete quantifier");
        r->pos = s;
    }
    return false;
}

static bool eatPatternCharacters(RegexpParser *r) {
    int s = r->pos;
    int ch;
    while ((ch = current(r)) != -1 && !IsSyntaxCharacter(ch)) advance(r);
    return r->pos != s;
}

static bool eatAtom(RegexpParser *r) {
    return eatPatternCharacters(r) || eat(r, 0x2E) || eatReverseSolidusAtomEscape(r) || eatCharacterClass(r) ||
           eatUncapturingGroup(r) || eatCapturingGroup(r);
}
static bool eatReverseSolidusAtomEscape(RegexpParser *r) {
    int s = r->pos;
    if (eat(r, 0x5C)) {
        if (eatAtomEscape(r)) return true;
        r->pos = s;
    }
    return false;
}

// eatModifiers: the C++ collected the modifier letters into a string and
// asked it only whether it was empty, held a letter twice, or held a given
// letter; per-letter counts (i, m, s) answer the same.
typedef struct Modifiers {
    int count[3];
    int total;
} Modifiers;
static int ModifierIndex(int ch) { return ch == 0x69 ? 0 : ch == 0x6d ? 1 : 2; }
static Modifiers eatModifiers(RegexpParser *r) {
    Modifiers m;
    memset(&m, 0, sizeof m);
    int ch;
    while ((ch = current(r)) != -1 && IsRegularExpressionModifier(ch)) {
        m.count[ModifierIndex(ch)]++;
        m.total++;
        advance(r);
    }
    return m;
}
static bool ModifiersHaveDuplicate(const Modifiers *m) {
    return m->count[0] > 1 || m->count[1] > 1 || m->count[2] > 1;
}

static bool eatUncapturingGroup(RegexpParser *r) {
    int s = r->pos;
    if (eat(r, 0x28)) {
        if (eat(r, 0x3F)) {
            if (r->ecmaVersion >= 16) {
                Modifiers addModifiers = eatModifiers(r);
                bool hasHyphen = eat(r, 0x2D);
                if (addModifiers.total != 0 || hasHyphen) {
                    if (ModifiersHaveDuplicate(&addModifiers)) rx_raise(r, "Duplicate regular expression modifiers");
                    if (hasHyphen) {
                        Modifiers removeModifiers = eatModifiers(r);
                        if (addModifiers.total == 0 && removeModifiers.total == 0 && current(r) == 0x3A)
                            rx_raise(r, "Invalid regular expression modifiers");
                        bool dup = ModifiersHaveDuplicate(&removeModifiers);
                        for (int k = 0; k < 3; k++)
                            if (removeModifiers.count[k] > 0 && addModifiers.count[k] > 0) dup = true;
                        if (dup) rx_raise(r, "Duplicate regular expression modifiers");
                    }
                }
            }
            if (eat(r, 0x3A)) {
                disjunction(r);
                if (eat(r, 0x29)) return true;
                rx_raise(r, "Unterminated group");
            }
        }
        r->pos = s;
    }
    return false;
}
static bool eatCapturingGroup(RegexpParser *r) {
    if (eat(r, 0x28)) {
        if (r->ecmaVersion >= 9)
            groupSpecifier(r);
        else if (current(r) == 0x3F)
            rx_raise(r, "Invalid group");
        disjunction(r);
        if (eat(r, 0x29)) {
            r->numCapturingParens += 1;
            return true;
        }
        rx_raise(r, "Unterminated group");
    }
    return false;
}

static bool eatInvalidBracedQuantifier(RegexpParser *r) {
    if (eatBracedQuantifier(r, true)) rx_raise(r, "Nothing to repeat");
    return false;
}
static bool eatSyntaxCharacter(RegexpParser *r) {
    int ch = current(r);
    if (IsSyntaxCharacter(ch)) {
        r->lastIntValue = ch;
        advance(r);
        return true;
    }
    return false;
}
static bool eatExtendedPatternCharacter(RegexpParser *r) {
    int ch = current(r);
    if (ch != -1 && ch != 0x24 && !(ch >= 0x28 && ch <= 0x2B) && ch != 0x2E && ch != 0x3F && ch != 0x5B &&
        ch != 0x5E && ch != 0x7C) {
        advance(r);
        return true;
    }
    return false;
}
static bool eatExtendedAtom(RegexpParser *r) {
    return eat(r, 0x2E) || eatReverseSolidusAtomEscape(r) || eatCharacterClass(r) || eatUncapturingGroup(r) ||
           eatCapturingGroup(r) || eatInvalidBracedQuantifier(r) || eatExtendedPatternCharacter(r);
}

static void groupSpecifier(RegexpParser *r) {
    if (eat(r, 0x3F)) {
        if (!eatGroupName(r)) rx_raise(r, "Invalid group");
        bool trackDisjunction = r->ecmaVersion >= 16;
        RxGroup *it = rx_find_group(r, &r->lastStringValue);
        if (it) {
            if (trackDisjunction) {
                for (size_t i = 0; i < it->branches.len; i++)
                    if (!BranchSeparatedFrom(it->branches.items[i], r->branchID))
                        rx_raise(r, "Duplicate capture group name");
            } else {
                rx_raise(r, "Duplicate capture group name");
            }
        }
        RxGroup *g = rx_group(r, &r->lastStringValue);
        if (trackDisjunction) array_push(&g->branches, r->branchID);
    }
}
static bool eatGroupName(RegexpParser *r) {
    r->lastStringValue.len = 0;
    if (eat(r, 0x3C)) {
        if (eatRegExpIdentifierName(r) && eat(r, 0x3E)) return true;
        rx_raise(r, "Invalid capture group name");
    }
    return false;
}
static bool eatRegExpIdentifierStart(RegexpParser *r) {
    int s = r->pos;
    bool forceU = r->ecmaVersion >= 11;
    int ch = rx_current(r, forceU);
    rx_advance(r, forceU);
    if (ch == 0x5C && eatRegExpUnicodeEscapeSequence(r, forceU)) ch = (int)r->lastIntValue;
    if (IsRegExpIdentifierStart(ch)) {
        r->lastIntValue = ch;
        return true;
    }
    r->pos = s;
    return false;
}
static bool eatRegExpIdentifierPart(RegexpParser *r) {
    int s = r->pos;
    bool forceU = r->ecmaVersion >= 11;
    int ch = rx_current(r, forceU);
    rx_advance(r, forceU);
    if (ch == 0x5C && eatRegExpUnicodeEscapeSequence(r, forceU)) ch = (int)r->lastIntValue;
    if (IsRegExpIdentifierPart(ch)) {
        r->lastIntValue = ch;
        return true;
    }
    r->pos = s;
    return false;
}
static bool eatRegExpIdentifierName(RegexpParser *r) {
    r->lastStringValue.len = 0;
    if (eatRegExpIdentifierStart(r)) {
        AppendCodePoint(&r->lastStringValue, r->lastIntValue);
        while (eatRegExpIdentifierPart(r)) AppendCodePoint(&r->lastStringValue, r->lastIntValue);
        return true;
    }
    return false;
}

static bool eatDecimalEscape(RegexpParser *r) {
    r->lastIntValue = 0;
    int ch = current(r);
    if (ch >= 0x31 && ch <= 0x39) {
        do {
            r->lastIntValue = 10 * r->lastIntValue + (ch - 0x30);
            advance(r);
        } while ((ch = current(r)) >= 0x30 && ch <= 0x39);
        return true;
    }
    return false;
}
static bool eatBackReference(RegexpParser *r) {
    int s = r->pos;
    if (eatDecimalEscape(r)) {
        double n = r->lastIntValue;
        if (r->switchU) {
            if (n > r->maxBackReference) r->maxBackReference = n;
            return true;
        }
        if (n <= r->numCapturingParens) return true;
        r->pos = s;
    }
    return false;
}
static bool eatKGroupName(RegexpParser *r) {
    if (eat(r, 0x6B)) {
        if (eatGroupName(r)) {
            JspU16View name = rx_dup(r, &r->lastStringValue);
            array_push(&r->backReferenceNames, name);
            return true;
        }
        rx_raise(r, "Invalid named reference");
    }
    return false;
}
static bool eatAtomEscape(RegexpParser *r) {
    if (eatBackReference(r) || eatCharacterClassEscape(r) || eatCharacterEscape(r) ||
        (r->switchN && eatKGroupName(r)))
        return true;
    if (r->switchU) {
        if (current(r) == 0x63) rx_raise(r, "Invalid unicode escape");
        rx_raise(r, "Invalid escape");
    }
    return false;
}

static bool eatControlEscape(RegexpParser *r) {
    int ch = current(r);
    int v = ch == 0x74 ? 0x09 : ch == 0x6E ? 0x0A : ch == 0x76 ? 0x0B : ch == 0x66 ? 0x0C : ch == 0x72 ? 0x0D : -1;
    if (v < 0) return false;
    r->lastIntValue = v;
    advance(r);
    return true;
}
static bool eatControlLetter(RegexpParser *r) {
    int ch = current(r);
    if (IsControlLetter(ch)) {
        r->lastIntValue = ch % 0x20;
        advance(r);
        return true;
    }
    return false;
}
static bool eatCControlLetter(RegexpParser *r) {
    int s = r->pos;
    if (eat(r, 0x63)) {
        if (eatControlLetter(r)) return true;
        r->pos = s;
    }
    return false;
}
static bool eatZero(RegexpParser *r) {
    if (current(r) == 0x30 && !IsDecimalDigit(rx_lookahead(r, false))) {
        r->lastIntValue = 0;
        advance(r);
        return true;
    }
    return false;
}
static bool eatRegExpUnicodeEscapeSequence(RegexpParser *r, bool forceU) {
    int s = r->pos;
    bool su = forceU || r->switchU;
    if (eat(r, 0x75)) {
        if (eatFixedHexDigits(r, 4)) {
            double lead = r->lastIntValue;
            if (su && lead >= 0xD800 && lead <= 0xDBFF) {
                int leadSurrogateEnd = r->pos;
                if (eat(r, 0x5C) && eat(r, 0x75) && eatFixedHexDigits(r, 4)) {
                    double trail = r->lastIntValue;
                    if (trail >= 0xDC00 && trail <= 0xDFFF) {
                        r->lastIntValue = (lead - 0xD800) * 0x400 + (trail - 0xDC00) + 0x10000;
                        return true;
                    }
                }
                r->pos = leadSurrogateEnd;
                r->lastIntValue = lead;
            }
            return true;
        }
        if (su && eat(r, 0x7B) && eatHexDigits(r) && eat(r, 0x7D) && r->lastIntValue >= 0 &&
            r->lastIntValue <= 0x10FFFF)
            return true;
        if (su) rx_raise(r, "Invalid unicode escape");
        r->pos = s;
    }
    return false;
}
static bool eatIdentityEscape(RegexpParser *r) {
    if (r->switchU) {
        if (eatSyntaxCharacter(r)) return true;
        if (eat(r, 0x2F)) {
            r->lastIntValue = 0x2F;
            return true;
        }
        return false;
    }
    int ch = current(r);
    if (ch != 0x63 && (!r->switchN || ch != 0x6B)) {
        r->lastIntValue = ch;
        advance(r);
        return true;
    }
    return false;
}
static bool eatCharacterEscape(RegexpParser *r) {
    return eatControlEscape(r) || eatCControlLetter(r) || eatZero(r) || eatHexEscapeSequence(r) ||
           eatRegExpUnicodeEscapeSequence(r, false) || (!r->switchU && eatLegacyOctalEscapeSequence(r)) ||
           eatIdentityEscape(r);
}

static int eatCharacterClassEscape(RegexpParser *r) {
    int ch = current(r);
    if (IsCharacterClassEscape(ch)) {
        r->lastIntValue = -1;
        advance(r);
        return CharSetOk;
    }
    bool negate = false;
    if (r->switchU && r->ecmaVersion >= 9 && ((negate = ch == 0x50) || ch == 0x70)) {
        r->lastIntValue = -1;
        advance(r);
        int result;
        if (eat(r, 0x7B) && (result = eatUnicodePropertyValueExpression(r)) && eat(r, 0x7D)) {
            if (negate && result == CharSetString) rx_raise(r, "Invalid property name");
            return result;
        }
        rx_raise(r, "Invalid property name");
    }
    return CharSetNone;
}
static void validateUnicodePropertyNameAndValue(RegexpParser *r, StrView name, StrView value) {
    int set = 0;  // 1: generalCategory, 2: script
    if (sv_eq_cstr(name, "General_Category") || sv_eq_cstr(name, "gc"))
        set = 1;
    else if (sv_eq_cstr(name, "Script") || sv_eq_cstr(name, "sc") || sv_eq_cstr(name, "Script_Extensions") ||
             sv_eq_cstr(name, "scx"))
        set = 2;
    if (!set) rx_raise(r, "Invalid property name");
    if (!(set == 1 ? InGeneralCategory(value) : InScript(r->unicodeVersion, value)))
        rx_raise(r, "Invalid property value");
}
static int validateUnicodePropertyNameOrValue(RegexpParser *r, StrView nameOrValue) {
    if (InBinary(r->unicodeVersion, nameOrValue)) return CharSetOk;
    if (r->switchV && InBinaryOfStrings(r->unicodeVersion, nameOrValue)) return CharSetString;
    rx_raise(r, "Invalid property name");
}
static int eatUnicodePropertyValueExpression(RegexpParser *r) {
    int s = r->pos;
    if (eatUnicodePropertyName(r) && eat(r, 0x3D)) {
        str_clear(&r->name8);
        jsp_to_wtf8(&r->name8, jsp_u16_view(&r->lastStringValue));
        if (eatUnicodePropertyValue(r)) {
            str_clear(&r->value8);
            jsp_to_wtf8(&r->value8, jsp_u16_view(&r->lastStringValue));
            validateUnicodePropertyNameAndValue(r, str_view(&r->name8), str_view(&r->value8));
            return CharSetOk;
        }
    }
    r->pos = s;
    if (eatUnicodePropertyValue(r)) {
        str_clear(&r->value8);
        jsp_to_wtf8(&r->value8, jsp_u16_view(&r->lastStringValue));
        return validateUnicodePropertyNameOrValue(r, str_view(&r->value8));
    }
    return CharSetNone;
}
static bool eatUnicodePropertyName(RegexpParser *r) {
    int ch;
    r->lastStringValue.len = 0;
    while (IsUnicodePropertyNameCharacter(ch = current(r))) {
        AppendCodePoint(&r->lastStringValue, ch);
        advance(r);
    }
    return r->lastStringValue.len != 0;
}
static bool eatUnicodePropertyValue(RegexpParser *r) {
    int ch;
    r->lastStringValue.len = 0;
    while (IsUnicodePropertyValueCharacter(ch = current(r))) {
        AppendCodePoint(&r->lastStringValue, ch);
        advance(r);
    }
    return r->lastStringValue.len != 0;
}

static void nonEmptyClassRanges(RegexpParser *r) {
    while (eatClassAtom(r)) {
        double left = r->lastIntValue;
        if (eat(r, 0x2D) && eatClassAtom(r)) {
            double right = r->lastIntValue;
            if (r->switchU && (left == -1 || right == -1)) rx_raise(r, "Invalid character class");
            if (left != -1 && right != -1 && left > right) rx_raise(r, "Range out of order in character class");
        }
    }
}
static bool eatCharacterClass(RegexpParser *r) {
    if (eat(r, 0x5B)) {
        bool negate = eat(r, 0x5E);
        int result = classContents(r);
        if (!eat(r, 0x5D)) rx_raise(r, "Unterminated character class");
        if (negate && result == CharSetString) rx_raise(r, "Negated character class may contain strings");
        return true;
    }
    return false;
}
static int classContents(RegexpParser *r) {
    if (current(r) == 0x5D) return CharSetOk;
    if (r->switchV) return classSetExpression(r);
    nonEmptyClassRanges(r);
    return CharSetOk;
}
static bool eatClassAtom(RegexpParser *r) {
    int s = r->pos;
    if (eat(r, 0x5C)) {
        if (eatClassEscape(r)) return true;
        if (r->switchU) {
            int ch1 = current(r);
            if (ch1 == 0x63 || IsOctalDigit(ch1)) rx_raise(r, "Invalid class escape");
            rx_raise(r, "Invalid escape");
        }
        r->pos = s;
    }
    int ch = current(r);
    if (ch != 0x5D) {
        r->lastIntValue = ch;
        advance(r);
        return true;
    }
    return false;
}
static bool eatClassEscape(RegexpParser *r) {
    int s = r->pos;
    if (eat(r, 0x62)) {
        r->lastIntValue = 0x08;
        return true;
    }
    if (r->switchU && eat(r, 0x2D)) {
        r->lastIntValue = 0x2D;
        return true;
    }
    if (!r->switchU && eat(r, 0x63)) {
        if (eatClassControlLetter(r)) return true;
        r->pos = s;
    }
    return eatCharacterClassEscape(r) || eatCharacterEscape(r);
}

static int classSetExpressionBody(RegexpParser *r) {
    int result = CharSetOk, subResult;
    if (eatClassSetRange(r)) {
    } else if ((subResult = eatClassSetOperand(r))) {
        if (subResult == CharSetString) result = CharSetString;
        int s = r->pos;
        while (eatChars(r, 0x26, 0x26)) {
            if (current(r) != 0x26 && (subResult = eatClassSetOperand(r))) {
                if (subResult != CharSetString) result = CharSetOk;
                continue;
            }
            rx_raise(r, "Invalid character in character class");
        }
        if (s != r->pos) return result;
        while (eatChars(r, 0x2D, 0x2D)) {
            if (eatClassSetOperand(r)) continue;
            rx_raise(r, "Invalid character in character class");
        }
        if (s != r->pos) return result;
    } else {
        rx_raise(r, "Invalid character in character class");
    }
    for (;;) {
        if (eatClassSetRange(r)) continue;
        subResult = eatClassSetOperand(r);
        if (!subResult) return result;
        if (subResult == CharSetString) result = CharSetString;
    }
}
static int classSetExpression(RegexpParser *r) {
    depth_enter(r);
    int result = classSetExpressionBody(r);
    depth_leave(r);
    return result;
}
static bool eatClassSetRange(RegexpParser *r) {
    int s = r->pos;
    if (eatClassSetCharacter(r)) {
        double left = r->lastIntValue;
        if (eat(r, 0x2D) && eatClassSetCharacter(r)) {
            double right = r->lastIntValue;
            if (left != -1 && right != -1 && left > right) rx_raise(r, "Range out of order in character class");
            return true;
        }
        r->pos = s;
    }
    return false;
}
static int eatNestedClass(RegexpParser *r) {
    int s = r->pos;
    if (eat(r, 0x5B)) {
        bool negate = eat(r, 0x5E);
        int result = classContents(r);
        if (eat(r, 0x5D)) {
            if (negate && result == CharSetString) rx_raise(r, "Negated character class may contain strings");
            return result;
        }
        r->pos = s;
    }
    if (eat(r, 0x5C)) {
        int result1 = eatCharacterClassEscape(r);
        if (result1) return result1;
        r->pos = s;
    }
    return CharSetNone;
}
static int classString(RegexpParser *r) {
    int count = 0;
    while (eatClassSetCharacter(r)) ++count;
    return count == 1 ? CharSetOk : CharSetString;
}
static int classStringDisjunctionContents(RegexpParser *r) {
    int result = classString(r);
    while (eat(r, 0x7C))
        if (classString(r) == CharSetString) result = CharSetString;
    return result;
}
static int eatClassStringDisjunction(RegexpParser *r) {
    int s = r->pos;
    if (eatChars(r, 0x5C, 0x71)) {
        if (eat(r, 0x7B)) {
            int result = classStringDisjunctionContents(r);
            if (eat(r, 0x7D)) return result;
        } else {
            rx_raise(r, "Invalid escape");
        }
        r->pos = s;
    }
    return CharSetNone;
}
static int eatClassSetOperand(RegexpParser *r) {
    if (eatClassSetCharacter(r)) return CharSetOk;
    int res = eatClassStringDisjunction(r);
    return res ? res : eatNestedClass(r);
}
static bool eatClassSetReservedPunctuator(RegexpParser *r) {
    int ch = current(r);
    if (IsClassSetReservedPunctuator(ch)) {
        r->lastIntValue = ch;
        advance(r);
        return true;
    }
    return false;
}
static bool eatClassSetCharacter(RegexpParser *r) {
    int s = r->pos;
    if (eat(r, 0x5C)) {
        if (eatCharacterEscape(r) || eatClassSetReservedPunctuator(r)) return true;
        if (eat(r, 0x62)) {
            r->lastIntValue = 0x08;
            return true;
        }
        r->pos = s;
        return false;
    }
    int ch = current(r);
    if (ch < 0 || (ch == rx_lookahead(r, false) && IsClassSetReservedDoublePunctuatorCharacter(ch))) return false;
    if (IsClassSetSyntaxCharacter(ch)) return false;
    advance(r);
    r->lastIntValue = ch;
    return true;
}
static bool eatClassControlLetter(RegexpParser *r) {
    int ch = current(r);
    if (IsDecimalDigit(ch) || ch == 0x5F) {
        r->lastIntValue = ch % 0x20;
        advance(r);
        return true;
    }
    return false;
}
static bool eatHexEscapeSequence(RegexpParser *r) {
    int s = r->pos;
    if (eat(r, 0x78)) {
        if (eatFixedHexDigits(r, 2)) return true;
        if (r->switchU) rx_raise(r, "Invalid escape");
        r->pos = s;
    }
    return false;
}
static bool eatDecimalDigits(RegexpParser *r) {
    int s = r->pos;
    int ch;
    r->lastIntValue = 0;
    while (IsDecimalDigit(ch = current(r))) {
        r->lastIntValue = 10 * r->lastIntValue + (ch - 0x30);
        advance(r);
    }
    return r->pos != s;
}
static bool eatHexDigits(RegexpParser *r) {
    int s = r->pos;
    int ch;
    r->lastIntValue = 0;
    while (IsHexDigit(ch = current(r))) {
        r->lastIntValue = 16 * r->lastIntValue + HexToInt(ch);
        advance(r);
    }
    return r->pos != s;
}
static bool eatLegacyOctalEscapeSequence(RegexpParser *r) {
    if (eatOctalDigit(r)) {
        double n1 = r->lastIntValue;
        if (eatOctalDigit(r)) {
            double n2 = r->lastIntValue;
            if (n1 <= 3 && eatOctalDigit(r))
                r->lastIntValue = n1 * 64 + n2 * 8 + r->lastIntValue;
            else
                r->lastIntValue = n1 * 8 + n2;
        } else {
            r->lastIntValue = n1;
        }
        return true;
    }
    return false;
}
static bool eatOctalDigit(RegexpParser *r) {
    int ch = current(r);
    if (IsOctalDigit(ch)) {
        r->lastIntValue = ch - 0x30;
        advance(r);
        return true;
    }
    r->lastIntValue = 0;
    return false;
}
static bool eatFixedHexDigits(RegexpParser *r, int length) {
    int s = r->pos;
    r->lastIntValue = 0;
    for (int i = 0; i < length; ++i) {
        int ch = current(r);
        if (!IsHexDigit(ch)) {
            r->pos = s;
            return false;
        }
        r->lastIntValue = 16 * r->lastIntValue + HexToInt(ch);
        advance(r);
    }
    return true;
}

static void validate_run(JsParser *p, void *ctx) {
    (void)p;
    RegexpParser *r = (RegexpParser *)ctx;
    validateFlags(r);
    validatePattern(r);
}

void jsp_validateRegExpFlagsAndPattern(JsParser *p, int s, JspU16View pattern, JspU16View flags) {
    RegexpParser state;
    memset(&state, 0, sizeof state);
    state.p = p;
    state.ecmaVersion = p->ecmaVersion;
    state.unicodeVersion = p->ecmaVersion >= 14 ? 14 : p->ecmaVersion;
    if (state.unicodeVersion < 9) state.unicodeVersion = 9;
    arena_init(&state.mem);
    rx_reset(&state, s, pattern, flags);
    jsp_unwind_push(p, &state.u, rx_unwind);
    // try { validateFlags(); validatePattern(); } catch (const Abort&) {}
    jsp_try(p, JSP_EXC_REGEXP_ABORT, validate_run, &state, NULL, NULL);
    jsp_unwind_pop(p, &state.u);
    rx_free(&state);
}
