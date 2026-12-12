#ifndef MEP_BASE_DEFAULTS_H
#define MEP_BASE_DEFAULTS_H

// A C struct a C++ caller also uses directly (no shim type in between)
// keeps the default member initializers its C++ original had:
//
//     typedef struct GfxColor {
//         unsigned char r MEP_DEFAULT(0), ..., a MEP_DEFAULT(255);
//     } GfxColor;
//
// In C the initializer vanishes; in C++ it is `= 255`, so `GfxColor c;`
// means what `gfx::Color c;` always meant. One type for both languages:
// no conversion at the boundary, and arrays pass straight through.
// (C_MIGRATION_PLAN.md: goes when the last C++ caller does.)

#ifdef __cplusplus
#define MEP_DEFAULT(...) = __VA_ARGS__
#else
#define MEP_DEFAULT(...)
#endif

// A C function returning such a struct by value draws clang's
// -Wreturn-type-c-linkage (MSVC: C4190) when C++ sees its prototype: the
// initializers make the type "not C-like" to C++. The calling convention
// is unaffected -- Itanium (Linux/macOS) decides by the copy constructor
// and destructor, both still trivial, and MSVC x64 by user-provided
// constructors, of which there are none -- so the C and C++ views pass
// and return it identically. Wrap such prototypes in these.
#if defined(__cplusplus) && defined(__clang__)
#define MEP_BEGIN_C_STRUCT_RETURNS _Pragma("clang diagnostic push") _Pragma("clang diagnostic ignored \"-Wreturn-type-c-linkage\"")
#define MEP_END_C_STRUCT_RETURNS _Pragma("clang diagnostic pop")
#elif defined(__cplusplus) && defined(_MSC_VER)
#define MEP_BEGIN_C_STRUCT_RETURNS __pragma(warning(push)) __pragma(warning(disable : 4190))
#define MEP_END_C_STRUCT_RETURNS __pragma(warning(pop))
#else
#define MEP_BEGIN_C_STRUCT_RETURNS
#define MEP_END_C_STRUCT_RETURNS
#endif

#endif  // MEP_BASE_DEFAULTS_H
