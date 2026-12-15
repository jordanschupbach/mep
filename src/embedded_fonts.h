#ifndef MEP_EMBEDDED_FONTS_H
#define MEP_EMBEDDED_FONTS_H

// Each generated font array lives in one object. The UI, PDF renderer and
// SVG rasterizer share the bytes without parsing megabytes of initializers.
#ifdef __cplusplus
extern "C" {
#endif

typedef struct EmbeddedFont {
    const unsigned char *data;
    unsigned int size;
} EmbeddedFont;

extern const EmbeddedFont kLiberationSansRegularBytes;
extern const EmbeddedFont kLiberationSansBoldBytes;
extern const EmbeddedFont kLiberationSansItalicBytes;
extern const EmbeddedFont kLiberationSansBoldItalicBytes;

extern const EmbeddedFont kLiberationMonoRegularBytes;
extern const EmbeddedFont kLiberationMonoBoldBytes;
extern const EmbeddedFont kLiberationMonoItalicBytes;
extern const EmbeddedFont kLiberationMonoBoldItalicBytes;

extern const EmbeddedFont kLiberationSerifRegularBytes;
extern const EmbeddedFont kLiberationSerifBoldBytes;
extern const EmbeddedFont kLiberationSerifItalicBytes;
extern const EmbeddedFont kLiberationSerifBoldItalicBytes;

extern const EmbeddedFont kIconFontBytes;
extern const EmbeddedFont kSymbolFontBytes;

extern const EmbeddedFont kJetBrainsMonoRegularBytes;
extern const EmbeddedFont kEmojiFontBytes;

#ifdef __cplusplus
}
#endif

#endif
