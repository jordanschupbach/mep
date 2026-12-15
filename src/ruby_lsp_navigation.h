#ifndef MEP_RUBY_LSP_NAVIGATION_H
#define MEP_RUBY_LSP_NAVIGATION_H

#include "ruby_lsp_target.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { bool found; RubySourceRange range; Str text; } RubyNavigationHover;
typedef struct { StrView path; RubySourceRange range; } RubyNavigationLocation;
typedef ARRAY(RubyNavigationLocation) RubyNavigationLocations;
typedef ARRAY(RubySourceRange) RubyRenameRanges;

RubySourceRange ruby_navigation_range(TSNode node);
RubyNavigationHover ruby_navigation_hover(const RubyInferOps *doc, StrView path, const RubyTarget *target);
RubyNavigationLocations ruby_navigation_definitions(const RubyInferOps *doc, StrView path, const RubyTarget *target);
void ruby_navigation_locations_free(RubyNavigationLocations *locations);
RubyOccurrences ruby_navigation_references(const RubyInferOps *doc, const RubyTarget *target);
RubyRenameRanges ruby_navigation_rename(const RubyInferOps *doc, const RubyTarget *target, StrView name, Str *error);
void ruby_navigation_rename_free(RubyRenameRanges *ranges);

#ifdef __cplusplus
}
#endif
#endif
