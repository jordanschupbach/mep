#ifndef MEP_NOTEBOOK_DOC_H
#define MEP_NOTEBOOK_DOC_H

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"
#include "json.h"

// Jupyter notebook (.ipynb) support -- the raylib-free half, same
// reasoning as org_doc.h/sheet_doc.h: the notebook model, its JSON
// (nbformat 4) reader/writer, the text-view conversion, and the kernel
// wire protocol are all plain data + string code, usable/testable without
// a GL context. The editor owns the per-buffer NotebookSession (kernel
// process, run queue, cell edits); the UI owns drawing cell chrome and
// output blocks under each code cell.
//
// Key architectural decision (mirrors org's Kanban/Gantt views, not the
// spreadsheet's separate Workbook): a notebook buffer's Buffer::lines IS
// editable text -- the notebook rendered in the "percent" cell format
// Jupytext/VS Code/Spyder all understand:
//
//     # %% [markdown]
//     Some *markdown* prose, kept raw (not `# `-commented the way
//     Jupytext writes it -- this text is never run as a script).
//
//     # %%
//     print("a code cell")
//
// so every ordinary vim motion/edit/undo/search/LSP feature works on cell
// sources with no notebook-specific input mode at all. Only what the text
// can't carry -- outputs, execution counts, cell ids, notebook/cell
// metadata -- lives in the side model (NbDoc), re-attached to the
// current text by cell index/source (nb_sync_from_lines) and written
// back together with the text as real .ipynb JSON on `:w`.
//
// Scope, matching this repo's convention of naming exclusions:
//   - Outputs shown: text/plain (streams, results, tracebacks) and
//     image/png. Any other mime bundle (text/html, application/json,
//     widgets, ...) round-trips untouched through `raw` but displays as
//     its text/plain fallback, or a one-line placeholder without one.
//   - Markdown cells are shown as raw markdown source with markdown
//     syntax highlighting -- not rendered to rich text.
//   - Kernels are local processes, not Jupyter kernelspecs: the built-in
//     `python3` kernel is the local interpreter driven through
//     nb_kernel_script() over stdin/stdout JSON lines; every other
//     kernel (NbKernelSpec below -- R, node, bash, ... by default,
//     configurable from mep.opt.notebook_kernels) is either another
//     process speaking that same protocol or a stateless "script" runner
//     that gets each cell's code on stdin. No jupyter_client/ZMQ, no
//     stdin (input()) from a cell. A cell picks its kernel per cell
//     (`metadata.kernel`, see "Per-cell kernels" below).
//   - Cell attachments, nbformat < 4, and per-cell "title" text on a
//     `# %%` marker are not modeled (a title typed after the marker is
//     ignored and dropped on save).



typedef enum NbCellType { NB_CELL_CODE, NB_CELL_MARKDOWN, NB_CELL_RAW } NbCellType;

typedef enum NbOutputKind { NB_OUT_STREAM, NB_OUT_EXECUTE_RESULT, NB_OUT_DISPLAY_DATA, NB_OUT_ERROR } NbOutputKind;

// One output of a code cell. nb_output_init: a Stream with no text,
// execution_count -1. Owns everything; nb_output_free releases it.

typedef struct NbOutput {
    NbOutputKind kind;
    Str name;  // Stream: "stdout" or "stderr"
    Str text;  // text/plain: stream text, result repr, or an error's traceback joined by '\n'
    // image/png as base64 (whitespace stripped) for ExecuteResult/
    // DisplayData; empty when the bundle has no PNG. image_key is a
    // content hash of it (stable across frames, cheap to compare), what
    // ui_textures.c keys its decoded-texture cache by.
    Str image_png;
    Str image_key;
    int image_width;  // from the PNG IHDR; 0 = unknown
    int image_height;
    Str ename, evalue;  // Error
    int execution_count;  // ExecuteResult; -1 = null
    // The output's original JSON object when it was loaded from a file
    // rather than produced by this process's kernel -- written back
    // verbatim on save so mime types this viewer doesn't understand
    // survive a load/save round trip. Null for kernel-produced outputs.
    JsonValue raw;
} NbOutput;

typedef ARRAY(NbOutput) NbOutputArray;

typedef enum NbRunState { NB_RUN_IDLE, NB_RUN_QUEUED, NB_RUN_RUNNING } NbRunState;

// nb_cell_init: a Code cell, null metadata, execution_count -1, uid 0.
typedef struct NbCell {
    NbCellType type;
    Str id;       // nbformat 4.5 cell id; generated when missing
    Str source;   // lines joined by '\n', no trailing newline
    JsonValue metadata;  // preserved verbatim (an object)
    NbOutputArray outputs;  // code cells only
    int execution_count;    // -1 = null
    // Process-unique tag assigned by the editor session so an in-flight
    // kernel reply can find its cell after edits have shifted indices.
    int uid;
    // Transient run state (never persisted).
    NbRunState run_state;
} NbCell;

typedef ARRAY(NbCell) NbCellArray;

// nb_doc_init: no cells, null metadata, nbformat 4.5.
typedef struct NbDoc {
    NbCellArray cells;
    JsonValue metadata;  // notebook-level metadata (kernelspec, language_info, ...) preserved verbatim
    int nbformat;
    int nbformat_minor;
} NbDoc;

void nb_output_init(NbOutput *o);
void nb_output_free(NbOutput *o);
void nb_cell_init(NbCell *c);
void nb_cell_free(NbCell *c);
void nb_doc_init(NbDoc *d);
void nb_doc_free(NbDoc *d);
/** @brief Deep copies (`dst` initialised here). */
void nb_output_copy(NbOutput *dst, const NbOutput *src);
void nb_cell_copy(NbCell *dst, const NbCell *src);
void nb_doc_copy(NbDoc *dst, const NbDoc *src);

// --- Extension check ---------------------------------------------------
bool nb_is_ipynb_path(StrView path);

// --- nbformat JSON <-> NbDoc ---------------------------------------------
// Parse failure leaves *out untouched and puts a short reason in *error
// (replaced, when non-null). A notebook with no "cells" key is rejected;
// unknown cell types load as Raw. On success *out (freed first) is the
// notebook.
bool nb_parse(StrView json_text, NbDoc *out, Str *error);
// Pretty-printed (1-space indent, Jupyter's own style) nbformat 4 JSON,
// appended to *out. Cells/outputs produced here use nbformat's
// alphabetical key order; preserved `metadata`/`raw` objects keep their
// own.
void nb_serialize(const NbDoc *doc, Str *out);
// A fresh 8-hex-digit cell id.
Str nb_new_cell_id(void);

// --- Text view (percent format) ------------------------------------------
const char *nb_cell_marker(NbCellType type);  // "# %%", "# %% [markdown]", "# %% [raw]"
// True if `line` is a cell marker; *type receives the cell type it opens.
bool nb_parse_marker(StrView line, NbCellType *type);
// Marker + source lines per cell, one blank line between cells, appended
// to *out.
void nb_to_lines(const NbDoc *doc, StrList *out);

// nb_span_init: marker_row -1, close_row -1, eval true, a Code span.
typedef struct NbCellSpan {
    int marker_row;  // -1: implicit leading cell (content before the first marker)
    int first_row;   // first body row
    int end_row;     // one past the last body row (== first_row for an empty body)
    NbCellType type;
    // R Markdown only (nb_scan_rmd_chunks): a code chunk's closing ```
    // row, which belongs to the chunk but not to its body -- the row its
    // output block hangs under. -1 for percent-format cells, whose last
    // body row (end_row - 1) plays that part.
    int close_row;
    Str engine;  // R Markdown chunk engine as written ("r", "python", ...)
    Str label;   // R Markdown chunk label, "" when unnamed
    bool eval;   // R Markdown: false for eval=FALSE chunks
    Str indent;  // R Markdown: the opener's `[\t >]*` prefix, stripped from the code
} NbCellSpan;

typedef ARRAY(NbCellSpan) NbSpanArray;

void nb_span_init(NbCellSpan *s);
void nb_span_free(NbCellSpan *s);
/** @brief A copy (`dst` initialised here). */
void nb_span_copy(NbCellSpan *dst, const NbCellSpan *src);
void nb_spans_free(NbSpanArray *spans);

// Every cell in `lines` (n of them), in order, appended to *out. A
// leading run of lines before the first marker is an implicit Code cell
// only if it has non-blank content; otherwise it's skipped (so a blank
// first line doesn't create a cell).
void nb_scan_cells(const StrView *lines, size_t n, NbSpanArray *out);
// The span's body joined by '\n' with trailing blank lines dropped (the
// blank separator line nb_to_lines emits between cells isn't source),
// appended to *out.
void nb_span_source(const StrView *lines, size_t n, const NbCellSpan *span, Str *out);
// Index of the span containing `row` (marker, body or closing-fence
// row), or -1.
int nb_span_at_row(const NbCellSpan *spans, size_t n, int row);
// The last row a span owns: an R Markdown chunk's closing fence, else its
// last body row (the marker row for an empty body).
int nb_span_last_row(const NbCellSpan *span);

// Re-attaches doc->cells to the text's current cells. Same cell count:
// each cell just takes its span's source/type in place (an in-place edit
// keeps its outputs, like editing a cell in Jupyter does). Different
// count (a marker was added/removed): cells are re-matched to spans by
// exact source+type in document order; unmatched spans become fresh
// cells (new id, uid from *next_uid), unmatched old cells are dropped.
// A fresh cell inherits the kernel (metadata.kernel) of the cell right
// above it in the new order -- a new block keeps running on whatever
// the previous one used, whether it came from NotebookInsertCell or a
// hand-typed `# %%`. A cell whose type changed away from Code loses its
// outputs.
void nb_sync_from_lines(NbDoc *doc, const StrView *lines, size_t nlines, const NbCellSpan *spans, size_t nspans,
                        int *next_uid);

// --- R Markdown (.Rmd) ---------------------------------------------------
// An .Rmd buffer is a notebook too (the editor's NotebookSession with
// NB_FORMAT_RMD), but its text is never rewritten: Buffer::lines is the
// file exactly as on disk, cells are read off its knitr chunk fences
// rather than `# %%` markers, `:w` writes the text as-is, and outputs live
// only in the session plus a cache file outside the document
// (nb_serialize_output_cache) -- knitr owns what a rendered document
// shows, the way RStudio's notebook mode leaves the .Rmd alone.
//
//     ---                       <- prose (Markdown span), YAML included
//     title: "x"
//     ---
//     ```{r setup, echo=FALSE}  <- marker_row: the chunk header
//     x <- 1                    <- body: first_row .. end_row - 1
//     ```                       <- close_row; outputs draw below it
//
// A fence without braces (```r) is a code *display*, not a chunk -- knitr
// never runs it, so neither does this. Quarto (.qmd) uses the same chunk
// syntax and is the one-line extension of nb_is_rmd_path, left out for
// now.
typedef enum NbFormat { NB_FORMAT_IPYNB, NB_FORMAT_RMD } NbFormat;
bool nb_is_rmd_path(StrView path);

typedef struct NbOption {
    Str key, value;
} NbOption;

typedef ARRAY(NbOption) NbOptionArray;

// nb_rmd_header_init: everything empty, eval true.
typedef struct NbRmdChunkHeader {
    Str engine;  // first word inside the braces, as written
    Str label;   // `{r label}`, `{r, label}` or `label="..."`
    // Every k=v option in order, values verbatim (quotes kept).
    NbOptionArray options;
    bool eval;   // eval=FALSE / eval=F
    Str indent;  // what precedes the backticks: spaces, tabs, `>`
    Str fence;   // indent plus the backticks; a close repeats it exactly
} NbRmdChunkHeader;

void nb_rmd_header_init(NbRmdChunkHeader *h);
void nb_rmd_header_free(NbRmdChunkHeader *h);

// Parses a chunk-opening line as knitr does (```{engine ...}, three or
// more backticks, optional leading indentation or blockquote `>`s). False
// for anything else, including a plain ```r fence. On success *out (when
// non-null; freed first) is the header and `*fence_len` the backtick
// count.
bool nb_parse_rmd_chunk_header(StrView line, NbRmdChunkHeader *out, int *fence_len);
// Every chunk and the prose between them, in order, appended to *out:
// chunks are Code spans (marker_row = header row, close_row = closing
// fence, or the last row for an unclosed chunk that runs to EOF), each
// stretch of prose with any non-blank text is one Markdown span
// (marker_row = -1). Chunks are exactly knitr's (see the definition), so
// a ```{r} quoted inside a plain ```` / ~~~ fence is a chunk, because
// knitr runs it.
void nb_scan_rmd_chunks(const StrView *lines, size_t n, NbSpanArray *out);
// `lines` with everything that is not prose blanked to spaces (same byte
// lengths, so columns still line up), appended to *out: YAML front
// matter, chunks, plain code fences and inline code. What the LaTeX
// preview scans in an .Rmd, so `results$run` in R is never taken for the
// start of a formula.
void nb_mask_rmd_for_math(const StrView *lines, size_t n, StrList *out);

// The output cache an .Rmd's session keeps outside the document, appended
// to *out: one entry per code cell holding its source hash, label,
// execution count and outputs (nbformat output JSON, so PNGs stay
// base64). `spans` must be the scan `doc` was synced from (labels come
// from there).
void nb_serialize_output_cache(const NbDoc *doc, const NbCellSpan *spans, size_t nspans, Str *out);
// (The label is recorded for a human reading the file; matching is by
// source alone.)
// Puts cached outputs back on `doc`'s code cells: each takes the first
// unused entry whose source hash matches its current source, so identical
// chunks pair up in order. Unmatched entries are dropped -- a chunk edited
// while the file was closed comes back without its now-stale output.
// Returns how many cells got outputs back; unparsable input is a no-op.
int nb_apply_output_cache(NbDoc *doc, StrView json_text);

// --- Per-cell kernels ----------------------------------------------------
// One runnable kernel as offered in each code cell's kernel dropdown
// (DrawPane's notebook header) and registered from Lua
// (mep.opt.notebook_kernels -> mep.notebook_set_kernels). `name` is what a
// cell's `metadata.kernel` stores -- kept short and file-friendly, since
// it is written into the .ipynb; `display_name` is the dropdown label.
typedef enum NbKernelMode {
    // The interpreter in `command` runs nb_kernel_script() as a
    // persistent process (state carries across cells, matplotlib
    // figures come back inline) -- the built-in python3 kernel.
    NB_KERNEL_PYTHON,
    // `command` itself is a persistent process speaking the JSON-line
    // wire protocol at the bottom of this header (a user-supplied
    // driver for some other language).
    NB_KERNEL_PROTOCOL,
    // `command` (just the interpreter, "Rscript" when empty) runs
    // nb_r_kernel_script() as a persistent R session: state carries
    // across cells, every graphics page a cell draws comes back inline
    // as a PNG.
    NB_KERNEL_R,
    // Stateless: every run spawns `command` afresh with the cell's code
    // on stdin and shows its stdout/stderr (Rscript, node, bash, ...).
    // Nothing carries over between cells.
    NB_KERNEL_SCRIPT,
} NbKernelMode;

typedef struct NbKernelSpec {
    Str name;
    Str display_name;
    // Treesitter filetype key the cell body is highlighted with ("py",
    // "r", "js", "lua", ...; see treesitter_queries.c's grammar table). Empty:
    // no highlighting for that kernel's cells.
    Str language;
    StrList command;  // argv (Python mode: just the interpreter)
    NbKernelMode mode;
} NbKernelSpec;

// The cell-metadata key holding a cell's kernel name. Jupyter itself has
// no per-cell kernel; the key mirrors the SoS polyglot notebook's own
// convention, so such files load with their kernels intact.
#define NB_CELL_KERNEL_KEY "kernel"
// The explicit kernel name in a cell's metadata (metadata.kernel), or ""
// when the cell follows the notebook default; a view into `metadata`.
StrView nb_metadata_kernel(const JsonValue *metadata);
StrView nb_cell_kernel(const NbCell *cell);
void nb_set_cell_kernel(NbCell *cell, StrView name);
// Index of the spec named `name`, or -1.
int nb_find_kernel(const NbKernelSpec *specs, size_t n, StrView name);
// The kernel a cell with no explicit choice runs on, given the
// notebook-level metadata: the notebook's own kernelspec
// (metadata.kernelspec.name, or one whose language matches
// metadata.kernelspec.language / language_info.name) when that is a
// registered kernel, else the first registered kernel, else "python3".
Str nb_default_kernel(const JsonValue *doc_metadata, const NbKernelSpec *specs, size_t n);
// A spec's Jupyter-style language name ("python" for a "py" spec, ...),
// what nb_default_kernel matches kernelspec.language against.
StrView nb_kernel_language_name(const NbKernelSpec *spec);
// A stateless Script-mode kernel's finished run, folded into outputs the
// same shape a protocol kernel would have sent: `exit_code` != 0 becomes
// an Error output naming it (after any stderr text, which stays a plain
// stderr stream), -1 (could not start) names `command` instead.
// nb_script_exit_output fills *out (initialized) with that output and
// returns true, or returns false for exit code 0.
bool nb_script_exit_output(int exit_code, StrView command, NbOutput *out);
void nb_append_script_exit(NbCell *cell, int exit_code, StrView command);

// --- Output display ------------------------------------------------------
// How many text lines of one output block are shown before it's cut off
// with a "... (N more lines)" line, and how many buffer-line-heights an
// image output claims (derived from its aspect ratio, clamped).
enum {
    NB_MAX_OUTPUT_LINES = 40,
    NB_IMAGE_WIDTH_CHARS = 72,
    NB_IMAGE_MIN_SLOTS = 3,
    NB_IMAGE_MAX_SLOTS = 32,
};
// Total bytes of stream text kept per cell before further output is
// dropped with a trailing "[output truncated]" marker.
#define NB_MAX_STREAM_BYTES ((size_t)256 * 1024)
// The ratio assumed when no renderer has reported one yet (the built-in
// font at its default size).
#define NB_DEFAULT_CHAR_ASPECT 0.52

// `s` without CSI escape sequences or CRs, appended to *out.
void nb_strip_ansi(StrView s, Str *out);
// The lines an output renders as (ANSI stripped, capped at
// NB_MAX_OUTPUT_LINES + one truncation line), appended to *out. None for
// an image-only output (the texture stands in for text).
// nb_text_display_lines is the same for an output's text alone (one
// without an image).
void nb_output_display_lines(const NbOutput *out, StrList *lines);
void nb_text_display_lines(StrView text, StrList *lines);
// Visual slots (line-heights) one output claims: its display lines, or
// its image's slot count. `char_aspect` is the renderer's current
// char-width / line-height ratio (an image NB_IMAGE_WIDTH_CHARS wide is
// that many chars * char_aspect line-heights tall per unit of its own
// aspect) -- passed in rather than assumed so the reserved height matches
// what's actually drawn at any font size. Must be a pure function of the
// output data + that one number so every slot-counting site (DrawPane,
// its cursor lookup, ed_update_scroll_for_pane) agrees exactly.
// nb_text_output_slots is the text-only (no image) case.
int nb_output_slots(const NbOutput *out, double char_aspect);
int nb_text_output_slots(StrView text);
int nb_image_slots(int width, int height, double char_aspect);
// Sum over the cell's outputs -- the trailing block's height, 0 if none.
int nb_cell_output_slots(const NbCell *cell, double char_aspect);
// Reads width/height out of a base64 PNG's IHDR without a full decode.
bool nb_png_dimensions_from_base64(StrView b64, int *width, int *height);
// Cheap content hash (FNV-1a, 16 hex digits) for NbOutput::image_key,
// written into `buf`.
void nb_content_key(StrView data, char buf[17]);
// Appends one output (moved in: *out is left initialized), merging
// consecutive same-name streams into one (as Jupyter's own frontend does)
// and enforcing NB_MAX_STREAM_BYTES.
void nb_append_output(NbCell *cell, NbOutput *out);
// The pieces of nb_append_output, for callers holding outputs in other
// containers. Whether a new output of `kind`/`name` merges into a last
// output of `last_kind`/`last_name` (raw JSON null or not):
bool nb_stream_merges(NbOutputKind last_kind, StrView last_name, bool last_raw_null, NbOutputKind kind, StrView name);
// How many bytes of `add_len` new stream bytes to keep on a stream text
// already `have_len` long (0 for a new output), and whether the
// truncation note (NB_STREAM_TRUNCATED_NOTE) follows them.
size_t nb_stream_keep(size_t have_len, size_t add_len, bool *note);
#define NB_STREAM_TRUNCATED_NOTE "\n[output truncated]\n"

// --- Kernel wire protocol ------------------------------------------------
// mep -> kernel (one JSON object per line on the kernel's stdin):
//   {"op":"execute","id":N,"code":"..."}   {"op":"shutdown"}
// kernel -> mep (one JSON object per line on its stdout):
//   {"type":"ready","python":"3.12.1"}
//   {"type":"stream","id":N,"name":"stdout"|"stderr","text":"..."}
//   {"type":"execute_result","id":N,"text":"repr","png":"<b64>"|null}
//   {"type":"display_data","id":N,"png":"<b64>","text":"..."|null}
//   {"type":"error","id":N,"ename":"...","evalue":"...","traceback":[...]}
//   {"type":"done","id":N,"execution_count":K}
// nb_kernel_message_init: everything empty, id and execution_count -1.
typedef struct NbKernelMessage {
    Str type;
    int id;
    Str name, text, png;
    Str ename, evalue;
    StrList traceback;
    int execution_count;
    Str python;  // "ready"
} NbKernelMessage;

void nb_kernel_message_init(NbKernelMessage *m);
void nb_kernel_message_free(NbKernelMessage *m);
// On success *out (freed first) is the message.
bool nb_parse_kernel_message(StrView line, NbKernelMessage *out);
void nb_kernel_execute_request(int id, StrView code, Str *out);  // appended
const char *nb_kernel_shutdown_request(void);
// The Python program run as `python3 -u -c <script>`: a persistent
// namespace, IPython-style last-expression display, per-cell traceback
// trimming, and an inline matplotlib backend that ships figures back as
// PNG display_data at the end of each cell (or on plt.show()).
const char *nb_kernel_script(void);
// The R program run as `Rscript --no-save --no-restore -e <script>`: the
// same protocol from one persistent R session. Each request is parsed and
// evaluated expression by expression in the global environment, visible
// values auto-printed (so a ggplot draws); stdout is sunk away from the
// protocol stream and sent as stdout streams, message()/warning() as
// stderr streams, the first error stops the cell as an `error`; every
// page drawn on the per-request png() device is sent as display_data
// before `done`. SIGINT interrupts the running cell and leaves the
// session alive.
const char *nb_r_kernel_script(void);


#endif  // MEP_NOTEBOOK_DOC_H
