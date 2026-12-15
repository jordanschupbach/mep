#ifndef MEP_JAVA_LSP_VOCAB_H
#define MEP_JAVA_LSP_VOCAB_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Generated JDK signatures. A long type spans consecutive rows with the
// same name. Concatenate their data before reading the header and members.
typedef struct JavaVocabRow {
    const char *name;
    const char *data;
} JavaVocabRow;

extern const JavaVocabRow kJavaVocab[];
extern const size_t kJavaVocabCount;

#ifdef __cplusplus
}
#endif
#endif
