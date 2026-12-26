# Embedded fonts

Every font mep draws with is compiled into the binary, so the native and
wasm builds need no font files at run time. The fonts live here as plain
`.ttf` files; at configure time `mep_embed_fonts` in `CMakeLists.txt` turns
them into C byte arrays in `<build>/generated/<header>` (each font as
`static const unsigned char <symbol>[]` plus `<symbol>Len`), which
`src/embedded_fonts_*.c` include.

To replace a font, overwrite its file here (keep the name, or update the
`mep_embed_fonts` call) and reconfigure. Check coverage and outline format
with `tools/font_coverage.py` (`--sfnt`, `--check`, `--diff-ranges`) against
the file here. Licenses are in `third_party_licenses/`.

## `JetBrainsMono-Regular.ttf`

Generated header: `font_data.h` (`kJetBrainsMonoRegularTtf`)

```text
JetBrains Mono Regular, embedded so both the native and wasm builds load
a real monospace font with no external asset fetch/preload step.
SPDX-License-Identifier: OFL-1.1
https://github.com/JetBrains/JetBrainsMono
```

## `LiberationSans-{Regular,Bold,Italic,BoldItalic}.ttf`

Generated header: `office_font_data.h` (`kLiberationSans<Style>Ttf`)

```text
Liberation Sans (Regular/Bold/Italic/BoldItalic) -- the WYSIWYG office-
document pane's (src/office_doc.c, Mode::OfficeNormal/Insert/Visual)
body-text font, embedded the same way JetBrainsMono-Regular.ttf's JetBrains Mono
is: a real, permissively-licensed font with no external asset fetch/
preload step, for both the native and (eventual) wasm build. Chosen as
a metric-compatible Arial substitute over faking bold/italic via a
double-draw offset or shear-matrix transform on the single existing
JetBrains Mono weight -- real font-variant switching, not a hand-
derived-transform trick, given this project already hit a sign-error
bug doing exactly that kind of thing once (see pdf_doc.cpp's
stbtt_Rasterize offset history).
SPDX-License-Identifier: OFL-1.1
https://github.com/liberationfonts/liberation-fonts
```

## `LiberationSerif-{Regular,Bold,Italic,BoldItalic}.ttf`

Generated header: `office_font_data_serif.h` (`kLiberationSerif<Style>Ttf`)

```text
Liberation Serif (Regular/Bold/Italic/BoldItalic) -- one of the WYSIWYG
office-document pane's selectable font families (src/office_doc.c,
ed_set_office_font_family), embedded the same way LiberationSans's
Liberation Sans is.
SPDX-License-Identifier: OFL-1.1
https://github.com/liberationfonts/liberation-fonts
```

## `LiberationMono-{Regular,Bold,Italic,BoldItalic}.ttf`

Generated header: `office_font_data_mono.h` (`kLiberationMono<Style>Ttf`)

```text
Liberation Mono (Regular/Bold/Italic/BoldItalic) -- one of the WYSIWYG
office-document pane's selectable font families (src/office_doc.c,
ed_set_office_font_family), embedded the same way LiberationSans's
Liberation Sans is.
SPDX-License-Identifier: OFL-1.1
https://github.com/liberationfonts/liberation-fonts
```

## `SymbolsNerdFontMono-subset.ttf`

Generated header: `icon_font_data.h` (`kIconFontTtf`)

```text
Symbols Nerd Font Mono, subsetted (fonttools pyftsubset) down to the
Private-Use-Area glyph ranges ui_text.c's ui_icon_codepoint_ranges lists (a
broad set covering Devicons, Font Awesome (+ Extension), Octicons,
Powerline (+ Extra), Seti-UI + Custom, Weather Icons, Pomicons, Codicons,
and a handful of individual Material Design Icons mep's file-type icons
already used before this set grew -- see ui_icon_codepoint_ranges's own
comment for why the (enormous, ~6900-glyph) rest of Material Design Icons
is deliberately excluded. The full font is ~10,000 glyphs/2.5MB; this is
~2,600 glyphs/~1.1MB. Regenerate with:
  pyftsubset SymbolsNerdFontMono-Regular.ttf --output-file=icon_font_subset.ttf \
    --unicodes="<kIconCodepointRanges + kIconCodepointExtras, as U+lo-hi/U+cp>" \
    --no-hinting --desubroutinize
(source: github.com/ryanoasis/nerd-fonts release "Symbols Nerd Font Mono")
SPDX-License-Identifier: OFL-1.1
https://github.com/ryanoasis/nerd-fonts
```

## `NotoSansSymbols2-subset.ttf`

Generated header: `symbol_font_data.h` (`kSymbolFontTtf`)

```text
Noto Sans Symbols 2, subsetted (fonttools pyftsubset) to the Miscellaneous
Symbols/Dingbats/media-control-symbols ranges ui_text.c's
ui_symbol_codepoint_ranges lists, plus the full Braille Patterns block
(U+2800-28FF, spinner glyphs used by many CLI progress indicators --
present in this font, absent from both JetBrains Mono and Symbols Nerd
Font Mono) -- a fallback tier below g_terminal_font/g_icon_font (see
TerminalCellFont's/DrawUiText's own comments) for the handful of
ordinary (non-PUA) Unicode symbols that are in neither JetBrains Mono
nor Symbols Nerd Font Mono -- found empirically: Claude Code's own TUI
running inside :terminal uses U+23F5 (medium right-pointing triangle,
doubled, for its "auto mode on" indicator) and U+2733 (eight-spoked
asterisk), neither of which either embedded font has at all -- confirmed
via tools/font_coverage.py --check against both before reaching for a
third font.

Subsetted from the TrueType-flavored (glyf outlines) release, not the
CFF-flavored .otf Google Fonts also publishes -- STB_TRUETYPE_REMOVAL_
PLAN.md's Phase 1 font inventory found the original build of this file
had used the .otf source (CFF/Type2 charstring outlines), which
stb_truetype handled transparently but an in-house glyf-only rasterizer
(gfx/backend_native_text.c, see that plan) can not without a whole
second CFF interpreter. Every other embedded font already ships glyf
outlines, so re-subsetting from the .ttf source avoids that entirely
with no code-complexity cost -- same glyph coverage (all 537 codepoints
in kSymbolCodepointRanges, confirmed via tools/font_coverage.py
--diff-ranges), same license, same upstream family, just a different
outline format in the release Google Fonts happens to also publish.
Regenerate with:
  pyftsubset NotoSansSymbols2-Regular.ttf --output-file=symbol_subset.ttf \
    --unicodes="<kSymbolCodepointRanges, as U+lo-hi>" --no-hinting
then verify with tools/font_coverage.py --sfnt (must stay glyf) and
--diff-ranges (must fully cover kSymbolCodepointRanges).
(source: github.com/google/fonts/raw/main/ofl/notosanssymbols2/NotoSansSymbols2-Regular.ttf)
SPDX-License-Identifier: OFL-1.1
https://github.com/notofonts/noto-fonts
```

## `NotoEmoji-Regular-subset.ttf`

Generated header: `emoji_font_data.h` (`kEmojiFontTtf`)

```text
Noto Emoji (the MONOCHROME family -- deliberately not NotoColorEmoji:
its glyphs live in color tables (CBDT/COLR) that gfx/truetype.c's
glyf-only rasterizer can't read at all, and single-color outline emoji
match a terminal's aesthetic anyway), subsetted (fonttools pyftsubset)
to the pictograph blocks ui_emoji_codepoint_ranges draws from --
the fourth and lowest fallback tier (see TerminalCellFont/DrawUiText),
for emoji a real CLI emits into :terminal (starship's deno "sauropod"
U+1F995 was the motivating case) that no other embedded font covers.

Google publishes the monochrome family only as a variable font
(NotoEmoji[wght].ttf); the Regular instance is pinned first so the
embedded font needs no gvar handling. Regenerate with:
  fonttools varLib.instancer "NotoEmoji[wght].ttf" wght=400 \
    -o NotoEmoji-Regular.ttf
  pyftsubset NotoEmoji-Regular.ttf --output-file=emoji_subset.ttf \
    --unicodes="U+2600-27BF,U+2B00-2BFF,U+1F300-1F5FF,U+1F600-1F64F,U+1F680-1F6FF,U+1F900-1F9FF,U+1FA70-1FAFF" \
    --no-hinting
then verify with tools/font_coverage.py --sfnt (must stay glyf -- the
rasterizer renders nothing from a CFF/'OTTO' font) and --diff-ranges
against kEmojiCodepointRanges. The subset's 26xx-2Bxx blocks overlap
the symbol/icon tiers' claims on purpose: routing sends those to the
higher tiers, but keeping them here costs a few KB and lets
kEmojiCodepointRanges pick up stragglers without a font regen.
(source: github.com/google/fonts/raw/main/ofl/notoemoji/NotoEmoji[wght].ttf)
SPDX-License-Identifier: OFL-1.1
https://github.com/googlefonts/noto-emoji
```
