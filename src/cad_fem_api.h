#ifndef MEP_CAD_FEM_API_H
#define MEP_CAD_FEM_API_H

#include <stdbool.h>

#include "base/str.h"
#include "cad_doc.h"
#include "cad_fem_methods.h"
#include "cad_topology.h"
#include "fem_adapt.h"
#include "fem_mesh.h"
#include "fem_modal.h"
#include "fem_result.h"
#include "fem_static.h"
#include "fem_study.h"
#include "json.h"

// The CAD and FEM agent surface (plans/CAD_FEM_PLAN.md Part K).
//
// The method table itself lives in cad_fem_methods.h, which compiles
// without any of the kernel; this header is the session that implements
// it.
//
// ONE IMPLEMENTATION AND THREE ADAPTERS, which is the whole reason this
// file exists rather than the bindings being written three times. Part K
// asks for Lua functions, agent-RPC methods and MCP tools covering the
// same operations, and the obvious way to build that is three
// hand-maintained lists calling into the kernel -- which is three lists
// to keep in step, and they do not stay in step. Instead there is one
// table of methods here, with one dispatch, and each surface is a loop
// over that table:
//
//   * `src/lua_bind_lsp_util.c` turns every entry into `mep.part_*` / `mep.fem_*`,
//     converting Lua tables to JSON and back;
//   * `src/agent_rpc_methods.c` dispatches `part.*` / `fem.*` straight to it;
//   * `src/mcp_bridge.c` generates its tool declarations from the same
//     table, including the parameter documentation;
//   * and `MEP_AGENT_API.md` is checked against it by the test, so the
//     documentation cannot silently fall behind the code.
//
// WHY THE STATE IS HERE AND NOT IN THE EDITOR. A CAD document, a study, a
// mesh and a result are values, and every operation on them is a pure
// function that already exists. What the agent surface adds is a place to
// keep them between calls, which is a handle table and nothing more. Put
// in the editor it would be unreachable from a headless CLI (K.5) and
// from the tests; put here it is a plain object that anything can own.

// A document, its evaluated model, and what has been built on it.
typedef struct CadFemSession CadFemSession;

CadFemSession *cad_fem_session_new(void);
void cad_fem_session_free(CadFemSession *session);

// Dispatches one call: `out` (whatever it held is freed) becomes the
// result object and `error` is cleared first. Returns false with a
// message rather than aborting: every surface above has to turn a
// failure into its own shape of error, and a failure crossing a Lua or
// socket boundary as anything else is not that.
bool cad_fem_session_call(CadFemSession *session, StrView method, const JsonValue *params, JsonValue *out,
                          Str *error);

// What a handle actually holds, for a caller that needs the values
// rather than a JSON rendering of them.
//
// ADDED FOR THE VIEWER (Part L), and only for it. Everything else on
// this surface deliberately speaks JSON, because everything else is
// an *adapter* -- Lua, the socket, MCP -- and a shared JSON shape is
// what keeps the three of them identical. The viewer is not an
// adapter: it draws the model, and serialising a hundred thousand
// nodes into JSON so that it can parse them back would be absurd.
// Read-only pointers, valid until the handle is closed.
typedef struct CadFemResultView {
    const FemAnalysisModel *model;
    const FemStaticResult *statics;
    const FemModalResult *modes;
    bool has_modes;
} CadFemResultView;

bool cad_fem_session_look_up_result(const CadFemSession *session, int handle, CadFemResultView *out);
/** @brief The document's evaluated model, or NULL; valid until the next call on the session. */
const CadModel *cad_fem_session_look_up_document(const CadFemSession *session, int handle);

// How many of each thing is open, for tests and for `*.list`.
int cad_fem_session_document_count(const CadFemSession *session);
int cad_fem_session_study_count(const CadFemSession *session);
int cad_fem_session_mesh_count(const CadFemSession *session);
int cad_fem_session_result_count(const CadFemSession *session);

// A field by the name a caller typed: the display names
// (fem_scalar_field_name) and the compact aliases (`von_mises`,
// `stress_yy`) alike. Exposed because the viewer takes a field name from
// a script and has to resolve it the same way `fem.field` does -- two
// resolvers would mean two sets of accepted spellings.
FemScalarField cad_fem_field_by_name(StrView name, bool *ok);

// THE session. One per process, shared by every surface in it.
//
// There used to be two: `agent_rpc.cpp` held one and `lua_env.cpp` held
// another, so a document built by `mep.part_new` in Lua was invisible to
// `part.list` over the socket and the reverse. The comment on the first
// of them said exactly what the intent was -- "ONE PER PROCESS, NOT ONE
// PER CONNECTION... a document an agent built is a thing a human in the
// same editor should be able to mesh" -- and the second singleton
// silently made it untrue. Part L's viewer is what forced the issue: its
// script runs in Lua and the handles it builds have to be the ones the
// scene builder resolves.
CadFemSession *cad_fem_shared_session(void);

#endif
