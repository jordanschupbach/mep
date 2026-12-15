#pragma once

#include "ui_state.h"

#if !defined(__EMSCRIPTEN__)
void RegisterUiAutomationMethods(void);
void RegisterModel3DAgentMethods(void);
int RunHeadlessMepml(int argc, char **argv);
int RunHeadlessCadFem(const char *script, const char *output);
int RunHeadlessCadExport(const char *input, const char *output);
#endif
