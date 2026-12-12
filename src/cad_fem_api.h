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
//   * `src/lua_env.cpp` turns every entry into `mep.part_*` / `mep.fem_*`,
//     converting Lua tables to JSON and back;
//   * `src/agent_rpc.cpp` dispatches `part.*` / `fem.*` straight to it;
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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// cadfem::Session wraps a CadFemSession (its own, or the shared one) and
// converts Json to the C tree and back per call. LookUpResult and
// LookUpDocument hand out C++ copies of what a handle holds (fem::*
// results, cad::Model), kept in the wrapper: a result never changes, so
// it is converted once per handle; a document can, so it is converted
// again on every look-up into the same slot.
#include <map>
#include <string>

#include "base/cxx_shim.h"

namespace cadfem {

class Session {
public:
    Session() : c_(cad_fem_session_new()), owned_(true) {}
    ~Session() {
        if (owned_) cad_fem_session_free(c_);
    }
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    bool Call(const std::string &method, const Json &params, Json *out, std::string *error) {
        JsonValue p = params.ToC();
        JsonValue o;
        json_init(&o);
        Str e = STR_INIT;
        const bool ok = cad_fem_session_call(c_, mepc::sv(method), &p, &o, &e);
        *out = Json::FromC(o);
        *error = mepc::take_std(e);
        json_free(&p);
        json_free(&o);
        Prune();
        return ok;
    }

    struct ResultView {
        const fem::AnalysisModel *model = nullptr;
        const fem::StaticResult *statics = nullptr;
        const fem::ModalResult *modes = nullptr;
        bool has_modes = false;
    };
    bool LookUpResult(int handle, ResultView *out) const {
        CadFemResultView c;
        if (out == nullptr || !cad_fem_session_look_up_result(c_, handle, &c)) return false;
        auto found = results_.find(handle);
        if (found == results_.end()) {
            Held &held = results_[handle];
            fem::study_detail::FromC(*c.model, &held.model);
            fem::static_detail::FromC(*c.statics, &held.result);
            const FemModalResult &m = *c.modes;
            held.modes.ok = m.ok;
            held.modes.error = mepc::to_std(m.error);
            held.modes.warnings = mepc::to_std(m.warnings);
            fem::result_detail::Read(&held.modes.eigenvalue, m.eigenvalue);
            fem::result_detail::Read(&held.modes.frequency, m.frequency);
            held.modes.shape = fem::modal_detail::Shapes(m.shape);
            held.modes.rigid_body_modes = m.rigid_body_modes;
            held.modes.modes_below = m.modes_below;
            held.modes.sturm_agrees = m.sturm_agrees;
            held.modes.iterations = m.iterations;
            found = results_.find(handle);
        }
        out->model = &found->second.model;
        out->statics = &found->second.result;
        out->modes = &found->second.modes;
        out->has_modes = c.has_modes;
        return true;
    }
    const cad::Model *LookUpDocument(int handle) const {
        const CadModel *c = cad_fem_session_look_up_document(c_, handle);
        if (c == nullptr) return nullptr;
        cad::Model &slot = documents_[handle];
        slot = cad::feature_detail::ModelFromC(*c);
        return &slot;
    }

    int DocumentCount() const { return cad_fem_session_document_count(c_); }
    int StudyCount() const { return cad_fem_session_study_count(c_); }
    int MeshCount() const { return cad_fem_session_mesh_count(c_); }
    int ResultCount() const { return cad_fem_session_result_count(c_); }

private:
    friend Session &SharedSession();
    explicit Session(CadFemSession *shared) : c_(shared), owned_(false) {}

    struct Held {
        fem::AnalysisModel model;
        fem::StaticResult result;
        fem::ModalResult modes;
    };
    // Drops the copies of handles that have been closed.
    void Prune() {
        for (auto it = results_.begin(); it != results_.end();) {
            CadFemResultView c;
            it = cad_fem_session_look_up_result(c_, it->first, &c) ? std::next(it) : results_.erase(it);
        }
        for (auto it = documents_.begin(); it != documents_.end();) {
            it = cad_fem_session_look_up_document(c_, it->first) != nullptr ? std::next(it) : documents_.erase(it);
        }
    }

    CadFemSession *c_;
    bool owned_;
    mutable std::map<int, Held> results_;
    mutable std::map<int, cad::Model> documents_;
};

inline fem::ScalarField FieldByName(const std::string &name, bool *ok) {
    return static_cast<fem::ScalarField>(cad_fem_field_by_name(mepc::sv(name), ok));
}

inline Session &SharedSession() {
    static Session session(cad_fem_shared_session());
    return session;
}

}  // namespace cadfem
#endif

#endif
