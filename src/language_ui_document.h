// Document UI and embedded-source adapters for the shared per-tab UI toggle.
// Included by main.cpp only; loaded after the document and Run commands.
#pragma once
#include "embed/language_ui/document.lua.h"

inline const char* BuiltinLanguageUiDocument() {
    return kEmbed_language_ui_document_lua;
}
