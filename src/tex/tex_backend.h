#ifndef MEP_TEX_BACKEND_H
#define MEP_TEX_BACKEND_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// The TeX switch's command table (plans/TEX_ENGINE_PLAN.md): how each
// engine a compile can run is spelled, in one place for both callers --
// the editor (kBuiltinTex's mep.tex_compile, through mep.tex_command) and
// mep-mepml's PDF export (tex_compile_with below).
//
// `builtin` is mep's own engine, the mep-tex helper beside the caller.
// `system` is one of tectonic, pdflatex, xelatex, lualatex or latexmk, or
// any argv typed as one string, where `%f` is the .tex file and `%o` the
// output directory (with no `%f`, the file goes last).

typedef struct TexEngineCommand {
    StrList argv;       // what to run (argv[0] the executable)
    Str exe;            // what has to be on PATH for it to run
    bool reruns;        // reruns itself for cross-references
    bool leaves_files;  // writes .log/.aux beside the PDF unasked
} TexEngineCommand;

void tex_engine_command_free(TexEngineCommand *c);

/**
 * @brief The command that compiles one .tex file with a configured engine.
 * @param engine "builtin" or "system".
 * @param system_command The system engine's name or argv string (ignored for builtin).
 * @param builtin_tool The mep-tex path to run for builtin.
 * @param tex The .tex file (absolute).
 * @param outdir Where the PDF goes.
 * @param keep_logs Whether the log should survive (tectonic deletes it unless asked).
 * @return The command (free it with tex_engine_command_free).
 */
TexEngineCommand tex_compile_command(StrView engine, StrView system_command, StrView builtin_tool, StrView tex,
                                     StrView outdir, bool keep_logs);

/** @brief How many system commands the settings panel offers by name. */
size_t tex_system_command_count(void);
/** @brief The i-th of them (tectonic, pdflatex, xelatex, lualatex, latexmk). */
const char *tex_system_command_name(size_t i);

/**
 * @brief Whether a TeX log asks for another pass (changed labels, a rerun request).
 * @param log_text The log's contents.
 * @return True when another pass would change the output.
 */
bool tex_log_wants_rerun(StrView log_text);

/**
 * @brief The line of a compile's output worth showing as its error.
 * @param lines The compile's stdout and stderr lines, in order (`n` of them).
 * @return tectonic's first real `error:`, else a TeX `! ...` message, else a
 * -file-line-error `file:12: ...`, else the last non-blank line; empty if none.
 */
Str tex_error_line(const StrView *lines, size_t n);

/**
 * @brief Compiles a .tex file synchronously with a configured engine (mep-mepml's PDF export).
 * @param engine "builtin" or "system".
 * @param system_command As for tex_compile_command.
 * @param builtin_tool As for tex_compile_command.
 * @param tex The .tex file (absolute).
 * @param outdir Where the PDF goes.
 * @param cwd The directory to run in (where relative \\input and pictures resolve).
 * @param err On failure, the reason (may be NULL).
 * @return True if outdir/<stem>.pdf was written. Aux files a bare engine leaves are removed.
 */
bool tex_compile_with(StrView engine, StrView system_command, StrView builtin_tool, StrView tex, StrView outdir,
                      StrView cwd, Str *err);

#endif
