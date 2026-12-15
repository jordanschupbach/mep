// mep-crystal-lsp's features (crystal_lsp.h) over the analysis in
// crystal_lsp_analysis.h and the standard library table in
// crystal_lsp_stdlib.h.

#include "crystal_lsp.h"

#include <algorithm>
#include <cctype>
#include <exception>
#include <filesystem>
#include <sys/stat.h>
#include <unordered_map>

#include "crystal_lsp_analysis.h"
#include "crystal_lsp_diagnostics.h"
#include "crystal_lsp_format.h"
#include "crystal_lsp_folds.h"
#include "crystal_lsp_positions.h"
#include "crystal_lsp_outline.h"
#include "crystal_lsp_completion.h"
#include "crystal_lsp_type_text.h"
#include "crystal_lsp_stdlib_lookup.h"
#include "crystal_syntax.h"

using namespace crlsp;

namespace {

// --- the standard library ----------------------------------------------------------------

// --- what is known about a method ------------------------------------------------------------

struct RenderedText {
    Str text{};
    ~RenderedText() { str_free(&text); }
    std::string Copy() const { return {str_cstr(&text), text.len}; }
};

std::string_view NameView(StrView view) { return {view.ptr ? view.ptr : "", view.len}; }

StrView TextView(std::string_view text) { return sv_make(text.data(), text.size()); }

std::vector<std::string> CopyDocumentLines(const StrList* lines) {
    std::vector<std::string> text;
    if (!lines) {
        text.emplace_back();
        return text;
    }
    text.reserve(lines->len);
    for (size_t i = 0; i < lines->len; ++i) text.emplace_back(NameView(str_view(&lines->items[i])));
    return text;
}

struct MethodInfo {
    std::string name;
    std::string signature;  // "def foo(a : Int32) : String"
    std::string params;     // "a : Int32" (inside the parentheses)
    std::string ret;
    std::string doc;
    std::string owner;
    bool class_method = false;
    bool is_macro = false;
    std::string path;  // where it is defined ("" this file, "<stdlib>")
    CrRange range;
};

std::string ParamsOf(const std::string& signature) {
    const auto params = crystal_lsp_signature_params(sv_make(signature.data(), signature.size()));
    return {params.ptr ? params.ptr : "", params.len};
}

MethodInfo FromStd(const CrystalStdMethod &m) {
    MethodInfo mi;
    mi.name = m.name;
    RenderedText signature;
    crystal_std_method_signature(&signature.text, &m);
    mi.signature = signature.Copy();
    mi.params = ParamsOf(m.args);
    mi.ret = m.ret;
    mi.doc = m.doc;
    mi.owner = m.owner;
    mi.class_method = m.kind == 1;
    mi.is_macro = m.kind == 2;
    mi.path = "<stdlib>";
    return mi;
}

MethodInfo FromDef(const Def &d, const std::string &path) {
    MethodInfo mi;
    mi.name = d.name;
    mi.signature = d.signature;
    mi.params = ParamsOf(d.signature);
    mi.ret = d.ret;
    mi.doc = d.doc;
    mi.owner = d.owner;
    mi.class_method = d.class_method;
    mi.is_macro = d.kind == "macro";
    mi.path = path;
    mi.range = d.range;
    return mi;
}

MethodInfo FromProject(const CrystalProjectDefinition& def) {
    MethodInfo method;
    method.name = NameView(def.name);
    method.signature = NameView(def.signature);
    method.params = ParamsOf(method.signature);
    method.ret = NameView(def.ret);
    method.doc = NameView(def.doc);
    method.owner = NameView(def.owner);
    method.class_method = def.class_method;
    method.is_macro = sv_eq_cstr(def.kind, "macro");
    method.path = NameView(def.path);
    const auto& range = def.range;
    method.range = {range.start_line, range.start_col, range.end_line, range.end_col};
    return method;
}

bool IsMethodKind(std::string_view kind) {
    return crystal_lsp_method_kind(sv_make(kind.data(), kind.size()));
}

// The methods of a type (instance or class side), nearest definition first.
std::vector<MethodInfo> LookupMethods(const Analysis& a, const CrystalProjectDefinitions* project, const CrystalMethodQuery& query,
                                      bool named) {
    std::vector<MethodInfo> out;
    struct Context {
        const Analysis& analysis;
        const CrystalProjectDefinitions* project;
        std::vector<MethodInfo>& result;
    } context{a, project, out};
    static constexpr CrystalMemberSearchOps ops{
        [](const void* data, bool from_project, size_t index) {
            const auto& state = *static_cast<const Context*>(data);
            if (from_project) {
                const auto& def = state.project->items[index];
                return CrystalAncestorDefinition{def.name, def.kind, def.superclass, def.owner, def.includes.len,
                                                  def.class_method};
            }
            const auto& def = state.analysis.defs[index];
            return CrystalAncestorDefinition{TextView(def.name), TextView(def.kind), TextView(def.superclass),
                                              TextView(def.owner), def.includes.size(), def.class_method};
        },
        [](const void* data, bool from_project, size_t definition, size_t index) {
            const auto& state = *static_cast<const Context*>(data);
            if (from_project) return str_view(&state.project->items[definition].includes.items[index]);
            return TextView(state.analysis.defs[definition].includes[index]);
        },
        [](void* data, bool from_project, size_t index) {
            auto& state = *static_cast<Context*>(data);
            state.result.push_back(from_project ? FromProject(state.project->items[index])
                                                : FromDef(state.analysis.defs[index], ""));
        },
        [](void* data, const CrystalStdMethod* method) {
            static_cast<Context*>(data)->result.push_back(FromStd(*method));
        },
        [](void* data) {
            auto& method = static_cast<Context*>(data)->result.emplace_back();
            method.name = "new";
            method.signature = "def self.new";
        },
    };
    const size_t project_count = project ? project->len : 0;
    if (named) crystal_lsp_methods_for(query, a.defs.size(), project_count, &ops, &context);
    else crystal_lsp_members(query.type, query.class_side, a.defs.size(), project_count, &ops, &context);
    return out;
}

std::vector<MethodInfo> MembersOf(const std::string& type, bool class_side, const Analysis& a, const CrystalProjectDefinitions* project) {
    return LookupMethods(a, project, {{}, TextView(type), false, false, class_side}, false);
}

// --- the cursor's context ----------------------------------------------------------------


struct CursorWord {
    int start = 0, end = 0;  // byte columns of the identifier being typed
    std::string prefix;
    char before = 0;  // '.', ':', '@' or 0
    int before_col = -1;
};

CursorWord WordAt(const std::string &s, int col) {
    const auto word = crystal_lsp_cursor_word(sv_make(s.data(), s.size()), col);
    return {word.start, word.end,
            s.substr(static_cast<size_t>(word.prefix_start), static_cast<size_t>(word.prefix_end - word.prefix_start)),
            word.before, word.before_col};
}

// Locals visible at a position: the cursor's scope up through blocks, bound before it.
std::vector<const Local *> VisibleLocals(const Analysis &a, int line, int col) {
    std::vector<const Local*> out;
    struct Context {
        const Analysis& analysis;
        std::vector<const Local*>& result;
    } context{a, out};
    crystal_lsp_visible_bindings(ScopeAt(a, line, col), line, col, [](const void* data, int index) {
        return static_cast<const Context*>(data)->analysis.scopes[static_cast<size_t>(index)].Bindings();
    }, [](const void* data, int index) {
        const auto& local = static_cast<const Context*>(data)->analysis.locals[static_cast<size_t>(index)];
        return CrystalBindingLocal{sv_make(local.name.data(), local.name.size()),
                                   local.def_range.start_line, local.def_range.start_col};
    }, [](void* data, int index) {
        auto& state = *static_cast<Context*>(data);
        state.result.push_back(&state.analysis.locals[static_cast<size_t>(index)]);
    }, &context);
    return out;
}

std::string EnclosingOwner(const Analysis &a, int line, int col) {
    const int s = ScopeAt(a, line, col);
    return a.scopes[static_cast<size_t>(s)].owner;
}

std::string LocalType(const Analysis &a, const Local &l) {
    if (l.declared_type) return TypeText(l.declared_type);
    if (l.first_value) return InferType(a, l.first_value);
    return "";
}

struct NameOcc {
    NameKind kind = NameKind::Call;
    std::string_view name, owner;
    const Node* node = nullptr;
};


NameOcc ReadName(const CrystalNameOccurrence& row) {
    const auto& occurrence = row.name;
    return {static_cast<NameKind>(occurrence.kind), NameView(occurrence.name), NameView(occurrence.owner),
            static_cast<const Node*>(row.node)};
}

std::string IvarType(const Analysis &a, std::string_view owner, std::string_view ivar) {
    struct Context {
        const Analysis& analysis;
        std::string rendered;
    } context{a, {}};
    static constexpr CrystalMemberTypeOps ops{
        [](const void* data, size_t index) {
            const auto& def = static_cast<const Context*>(data)->analysis.defs[index];
            const auto view = [](const std::string& text) { return sv_make(text.data(), text.size()); };
            return CrystalMemberDefinition{view(def.kind), view(def.name), view(def.owner), view(def.ret)};
        },
        [](void* data, const void* node, StrView* type) {
            const auto* declaration = static_cast<const Node*>(node);
            if (!declaration->is(NodeKind::TypeDeclaration)) return false;
            auto& state = *static_cast<Context*>(data);
            state.rendered = TypeText(declaration->declared_type);
            *type = sv_make(state.rendered.data(), state.rendered.size());
            return true;
        },
        [](void* data, const void* node) {
            const auto* assignment = static_cast<const Node*>(node);
            if (!assignment->is(NodeKind::Assign)) return StrView{};
            auto& state = *static_cast<Context*>(data);
            state.rendered = InferType(state.analysis, assignment->value_node);
            return sv_make(state.rendered.data(), state.rendered.size());
        },
    };
    const auto type = crystal_lsp_ivar_type(&a.names, a.defs.size(), sv_make(owner.data(), owner.size()),
                                           sv_make(ivar.data(), ivar.size()), &ops, &context);
    return std::string(NameView(type));
}

struct ReceiverType {
    std::string type;
    bool class_side = false;
};

std::string MethodRet(const std::string &type, const std::string &name, bool class_side, const Analysis &a,
                      const CrystalProjectDefinitions* project) {
    const auto methods = MembersOf(type, class_side, a, project);
    RenderedText output;
    crystal_lsp_method_return(&output.text, TextView(type), TextView(name), class_side, methods.size(),
        [](const void* data, size_t index) {
            const auto& method = (*static_cast<const std::vector<MethodInfo>*>(data))[index];
            return CrystalMethodReturn{TextView(method.name), TextView(method.ret)};
        }, &methods);
    return output.Copy();
}

ReceiverType ResolveReceiver(const Analysis &a, const std::string &text_in, int line, int col,
                             const CrystalProjectDefinitions* project) {
    struct Context {
        const Analysis& analysis;
        const CrystalProjectDefinitions* project;
        int line, column;
    } context{a, project, line, col};
    static constexpr CrystalReceiverOps ops{
        [](void* data, Str* output, StrView first, bool member) {
            const auto& state = *static_cast<const Context*>(data);
            const auto& analysis = state.analysis;
            const auto name_view = NameView(first);
            std::string type;
            if (member) {
                type = IvarType(analysis, EnclosingOwner(analysis, state.line, state.column), name_view);
            } else if (name_view == "self") {
                type = EnclosingOwner(analysis, state.line, state.column);
            } else {
                for (const Local* local : VisibleLocals(analysis, state.line, state.column)) {
                    if (local->name == name_view) type = LocalType(analysis, *local);
                }
                if (type.empty()) {
                    type = MethodRet(EnclosingOwner(analysis, state.line, state.column), std::string(name_view),
                                     false, analysis, state.project);
                }
                if (type.empty()) {
                    for (const Def& def : analysis.defs) {
                        if (def.name == name_view && !def.ret.empty() && IsMethodKind(def.kind)) type = def.ret;
                    }
                }
                if (type.empty()) {
                    size_t count;
                    const auto* methods = crystal_std_owner_methods(SV_LIT(""), &count);
                    for (size_t i = 0; i < count; ++i) {
                        if (methods[i].name == name_view && *methods[i].ret) {
                            type = methods[i].ret;
                            break;
                        }
                    }
                }
            }
            str_append(output, TextView(type));
        },
        [](void* data, Str* output, StrView type, StrView method, bool class_side) {
            const auto& state = *static_cast<const Context*>(data);
            const auto result = MethodRet(std::string(NameView(type)), std::string(NameView(method)),
                                          class_side, state.analysis, state.project);
            str_append(output, TextView(result));
        },
    };
    RenderedText type;
    const bool class_side = crystal_lsp_resolve_receiver(&type.text, TextView(text_in), &ops, &context);
    return {type.Copy(), class_side};
}


CrystalMethodText DescribeMethod(const MethodInfo& method) {
    return {TextView(method.signature), TextView(method.owner), TextView(method.doc)};
}

std::string MethodDoc(const MethodInfo& method) {
    RenderedText rendered;
    crystal_lsp_method_doc(&rendered.text, DescribeMethod(method));
    return rendered.Copy();
}

}  // namespace

// --- the project ----------------------------------------------------------------------------

namespace {

void IndexProjectDocument(CrystalProjectDefinitions* project, StrView path, const std::vector<std::string>& lines) {
    const auto analysis = Analyze(lines);
    static constexpr CrystalProjectIncludeOps ops{
        [](const void* data) {
            const auto& node = *static_cast<const Node*>(data);
            return CrystalProjectNode{static_cast<CrystalNodeKind>(node.kind), node.name_node,
                node.is(NodeKind::VisibilityModifier) ? node.exp : node.body, node.exps.size()};
        },
        [](const void* data, size_t index) -> const void* { return static_cast<const Node*>(data)->exps[index]; },
        [](Str* output, const void* data) {
            const auto text = TypeText(static_cast<const Node*>(data));
            str_append(output, TextView(text));
        },
    };
    crystal_lsp_project_index(project, path, analysis->root, &ops,
        analysis->defs.size(), [](const void* data, size_t index) {
            const auto& def = static_cast<const Analysis*>(data)->defs[index];
            const auto& range = def.range;
            return CrystalProjectDefinition{TextView(def.kind), TextView(def.owner), TextView(def.name),
                TextView(def.signature), TextView(def.doc), TextView(def.ret), TextView(def.superclass),
                {}, def.class_method, {range.start_line, range.start_col, range.end_line, range.end_col}, {}};
        }, analysis.get());
}

}  // namespace

void crystal_lsp_project_document(CrystalProjectDefinitions* definitions, StrView path, const StrList* lines) {
    IndexProjectDocument(definitions, path, CopyDocumentLines(lines));
}

void CrProjectAddFile(CrProject* project, const std::string& path, const std::vector<std::string>& lines) {
    IndexProjectDocument(&project->defs, TextView(path), lines);
}

// --- completion -----------------------------------------------------------------------------

namespace {

void EmitCompletions(const std::vector<std::string>& lines, int line, int col, const CrystalProjectDefinitions* project,
                     CrystalCompletionEmit emit, void* output) {
    if (line < 0 || line >= static_cast<int>(lines.size())) return;
    const std::string &s = lines[static_cast<size_t>(line)];
    const CursorWord w = WordAt(s, col);
    std::unique_ptr<Analysis> a = Analyze(lines);
    struct CompletionOutput {
        CrystalCompletion value{};
        ~CompletionOutput() { crystal_completion_free(&value); }
    } completion;
    crystal_completion_init(&completion.value, sv_make(w.prefix.data(), w.prefix.size()),
        w.start, std::min(col, static_cast<int>(s.size())), emit, output);
    struct Context {
        const Analysis& analysis;
        const CrystalProjectDefinitions* project;
        const std::string& text;
        const CursorWord& word;
        CrystalCompletionEmit emit;
        void* output;
        int line, col;
    } context{*a, project, s, w, emit, output, line, col};
    static constexpr CrystalCompletionOps ops{
        [](const void* data, size_t index) {
            const auto& def = static_cast<const Context*>(data)->analysis.defs[index];
            return CrystalCompletionDefinition{TextView(def.name), TextView(def.kind), TextView(def.owner),
                                                TextView(def.signature), TextView(def.doc)};
        },
        [](void* data, CrystalCompletion* output, StrView expression) {
            const auto& state = *static_cast<const Context*>(data);
            const auto receiver = ResolveReceiver(state.analysis, std::string(NameView(expression)), state.line,
                                                  state.col, state.project);
            if (receiver.type.empty()) return false;
            for (const auto& method : MembersOf(receiver.type, receiver.class_side, state.analysis, state.project)) {
                if (!method.name.empty() && !std::isalpha(static_cast<unsigned char>(method.name[0])) &&
                    method.name[0] != '_') continue;
                const auto doc = MethodDoc(method);
                crystal_completion_add(output, {TextView(method.name), TextView(method.signature), TextView(doc),
                    method.path == "<stdlib>" ? SV_LIT("2") : SV_LIT("1"),
                    static_cast<int>(method.is_macro ? CrLspKind::Function : CrLspKind::Method)});
            }
            return true;
        },
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            const auto owner = EnclosingOwner(state.analysis, state.line, state.col);
            const int start = state.word.start;
            const std::string_view text = state.text;
            const auto typed = text.substr(static_cast<size_t>(start), static_cast<size_t>(state.col - start));
            struct MemberOutput {
                const Context& context;
                std::string_view owner;
            } members{state, owner};
            crystal_lsp_member_completions(&state.analysis.names, TextView(owner), TextView(typed),
                [](void* context_data, StrView label) {
                    const auto& member = *static_cast<const MemberOutput*>(context_data);
                    const auto& query = member.context;
                    const auto type = IvarType(query.analysis, member.owner, NameView(label));
                    query.emit(query.output, {label, TextView(type), {}, {}, static_cast<int>(CrLspKind::Field)}, {},
                               query.word.start, query.col);
                }, &members);
        },
        [](void* data, CrystalCompletion* output) {
            const auto& state = *static_cast<const Context*>(data);
            for (const Local* local : VisibleLocals(state.analysis, state.line, state.col)) {
                const auto type = LocalType(state.analysis, *local);
                crystal_completion_add(output, {TextView(local->name), TextView(type), {}, SV_LIT("0"),
                                                  static_cast<int>(CrLspKind::Variable)});
            }
            const auto owner = EnclosingOwner(state.analysis, state.line, state.col);
            if (owner.empty()) return;
            for (const auto& method : MembersOf(owner, false, state.analysis, state.project)) {
                if (method.path == "<stdlib>" || method.name.empty() ||
                    !std::isalpha(static_cast<unsigned char>(method.name[0]))) continue;
                const auto doc = MethodDoc(method);
                crystal_completion_add(output, {TextView(method.name), TextView(method.signature), TextView(doc),
                    SV_LIT("1"), static_cast<int>(method.is_macro ? CrLspKind::Function : CrLspKind::Method)});
            }
        },
    };
    crystal_completion_collect(&completion.value, TextView(s), w.before, w.before_col, a->defs.size(),
                               project, &ops, &context);
}

}  // namespace

void crystal_lsp_document_completion(const StrList* lines, int line, int column, const CrystalProjectDefinitions* project,
                                     CrystalCompletionEmit emit, void* context) {
    EmitCompletions(CopyDocumentLines(lines), line, column, project, emit, context);
}

std::vector<CrLspCompletionItem> CrLspCompletions(const std::vector<std::string>& lines, int line, int col,
                                                  const CrProject* project) {
    std::vector<CrLspCompletionItem> result;
    EmitCompletions(lines, line, col, project ? &project->defs : nullptr, [](void* data, CrystalCompletionCandidate candidate,
                                                 StrView sort, int start, int end) {
        auto& output = *static_cast<std::vector<CrLspCompletionItem>*>(data);
        auto& item = output.emplace_back();
        item.label = NameView(candidate.label);
        item.insert_text = item.label;
        item.kind = static_cast<CrLspKind>(candidate.kind);
        item.detail = NameView(candidate.detail);
        item.documentation = NameView(candidate.documentation);
        item.replace_start = start;
        item.replace_end = end;
        item.sort_text = NameView(sort);
    }, &result);
    return result;
}

// --- what is under the cursor --------------------------------------------------------------

namespace {

struct Target {
    enum Kind { None = CRYSTAL_TARGET_NONE, Local = CRYSTAL_TARGET_LOCAL, Name = CRYSTAL_TARGET_NAME } kind = None;
    int local = -1;
    const CrystalNameOccurrence* name = nullptr;
    CrRange range;
};

Target TargetAt(const Analysis &a, int line, int col) {
    const auto target = crystal_lsp_cursor_target(line, col, a.local_occs.len, a.names.len,
        [](const void* data, size_t index) {
            return static_cast<const Analysis*>(data)->local_occs.items[index].reference.range;
        }, [](const void* data, size_t index) {
            return static_cast<const Analysis*>(data)->names.items[index].name.reference.range;
        }, &a);
    const auto& range = target.range;
    const CrRange selected{range.start_line, range.start_col, range.end_line, range.end_col};
    switch (target.kind) {
    case CRYSTAL_TARGET_LOCAL: return {Target::Local, a.local_occs.items[target.index].local, nullptr, selected};
    case CRYSTAL_TARGET_NAME: return {Target::Name, -1, &a.names.items[target.index], selected};
    case CRYSTAL_TARGET_NONE: return {};
    }
    return {};
}

// The methods a call or def name may refer to.
std::vector<MethodInfo> MethodsFor(const Analysis &a, const NameOcc &o, const CrystalProjectDefinitions* project) {
    const Node* node = o.node;
    const bool receiver = o.kind == NameKind::Call && node && node->obj;
    const bool definition = o.kind == NameKind::DefName;
    const bool class_side = receiver ? node->obj->is(NodeKind::Path) || node->obj->is(NodeKind::Generic)
                                     : definition && node && node->receiver;
    const std::string type = receiver ? (class_side ? TypeText(node->obj) : InferType(a, node->obj))
                                      : std::string(o.owner);
    return LookupMethods(a, project, {TextView(o.name), TextView(type), receiver, definition, class_side}, true);
}

struct TypeInfo {
    bool found = false;
    std::string text;
    std::string path;  // "" this file
    CrRange range;
};

TypeInfo TypeFor(const Analysis& a, std::string_view name, std::string_view owner, const CrystalProjectDefinitions* project) {
    struct Context {
        const Analysis& analysis;
        const CrystalProjectDefinitions* project;
    } context{a, project};
    RenderedText rendered;
    const auto found = crystal_lsp_type_lookup(&rendered.text, TextView(name), TextView(owner),
        a.defs.size(), project ? project->len : 0, [](const void* data, bool from_project, size_t index) {
            const auto& state = *static_cast<const Context*>(data);
            const auto view = [](const auto& def, StrView path) {
                const auto& range = def.range;
                return CrystalTypeDefinition{TextView(def.name), TextView(def.owner), TextView(def.kind),
                    TextView(def.signature), TextView(def.doc), path,
                    {range.start_line, range.start_col, range.end_line, range.end_col}};
            };
            if (!from_project) return view(state.analysis.defs[index], SV_LIT(""));
            const auto& def = state.project->items[index];
            return CrystalTypeDefinition{def.name, def.owner, def.kind, def.signature, def.doc, def.path, def.range};
        }, &context);
    if (!found.found) return {};
    const auto& range = found.range;
    return {true, rendered.Copy(), std::string(NameView(found.path)),
            {range.start_line, range.start_col, range.end_line, range.end_col}};
}

}  // namespace

// --- hover -------------------------------------------------------------------------------------

namespace {

bool EmitHover(const std::vector<std::string>& lines, int line, int col, const CrystalProjectDefinitions* project,
               CrystalNavigationEmit emit, void* output, CrRange* selected = nullptr) {
    const auto analysis = Analyze(lines);
    const auto target = TargetAt(*analysis, line, col);
    const auto kind = static_cast<CrystalTargetKind>(target.kind);
    struct Context {
        const Analysis& analysis;
        const CrystalProjectDefinitions* project;
        const Target& target;
        std::string type;
        std::vector<MethodInfo> methods;
    } context{*analysis, project, target, {}, {}};
    static constexpr CrystalHoverOps ops{
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            const auto& local = state.analysis.locals[static_cast<size_t>(state.target.local)];
            state.type = LocalType(state.analysis, local);
            return CrystalHoverLocal{TextView(local.name), TextView(state.type), local.is_param, local.is_block_param};
        },
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            state.methods = MethodsFor(state.analysis, ReadName(*state.target.name), state.project);
            return state.methods.size();
        },
        [](const void* data, size_t index) {
            return DescribeMethod(static_cast<const Context*>(data)->methods[index]);
        },
        [](void* data, Str* output) {
            const auto& state = *static_cast<const Context*>(data);
            const auto& target_name = state.target.name->name;
            const auto info = TypeFor(state.analysis, NameView(target_name.name), NameView(target_name.owner),
                                      state.project);
            if (info.found) str_append(output, TextView(info.text));
            return info.found;
        },
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            const auto& target_name = state.target.name->name;
            state.type = IvarType(state.analysis, NameView(target_name.owner), NameView(target_name.name));
            return TextView(state.type);
        },
    };
    RenderedText rendered;
    if (selected && kind != CRYSTAL_TARGET_NONE) *selected = target.range;
    if (!crystal_lsp_hover_text(&rendered.text, kind, target.name ? &target.name->name : nullptr, &ops, &context)) {
        return false;
    }
    const auto& range = target.range;
    emit(output, {range.start_line, range.start_col, range.end_line, range.end_col}, str_view(&rendered.text));
    return true;
}

}  // namespace

bool crystal_lsp_document_hover(const StrList* lines, int line, int column, const CrystalProjectDefinitions* project,
                                CrystalNavigationEmit emit, void* context) {
    return EmitHover(CopyDocumentLines(lines), line, column, project, emit, context);
}

CrLspHoverInfo CrLspHover(const std::vector<std::string>& lines, int line, int col, const CrProject* project) {
    CrLspHoverInfo result;
    result.found = EmitHover(lines, line, col, project ? &project->defs : nullptr, [](void* data, CrystalDiagRange, StrView text) {
        static_cast<CrLspHoverInfo*>(data)->text = NameView(text);
    }, &result, &result.range);
    return result;
}

// --- signature help -------------------------------------------------------------------------

namespace {

bool EmitSignatures(const std::vector<std::string>& lines, int line, int col, const CrystalProjectDefinitions* project,
                    CrystalSignatureBegin begin, CrystalSignaturePart parameter, void* output,
                    int* active_signature, int* active_parameter) {
    CrystalSignatureSite site;
    if (!crystal_lsp_signature_site(lines.size(), [](const void* data, size_t index) {
        const auto& text = (*static_cast<const std::vector<std::string>*>(data))[index];
        return sv_make(text.data(), text.size());
    }, &lines, line, col, &site)) return false;
    const std::string name(site.name.ptr, site.name.len);
    const int l = site.line;
    const int b = site.name_start;
    const int commas = site.commas;
    std::unique_ptr<Analysis> a = Analyze(lines);
    std::vector<MethodInfo> ms;
    if (site.has_receiver) {
        const std::string recv(site.receiver.ptr ? site.receiver.ptr : "", site.receiver.len);
        const ReceiverType rt = ResolveReceiver(*a, recv, l, b, project);
        if (!rt.type.empty()) {
            for (const MethodInfo &m : MembersOf(rt.type, rt.class_side, *a, project)) {
                if (m.name == name) ms.push_back(m);
            }
            if (name == "new" && rt.class_side) {
                for (const MethodInfo &m : MembersOf(rt.type, false, *a, project)) {
                    if (m.name == "initialize") {
                        MethodInfo n2 = m;
                        n2.signature = "def self.new(" + m.params + ")";
                        ms.push_back(n2);
                    }
                }
            }
        }
    } else {
        const auto owner = EnclosingOwner(*a, l, b);
        NameOcc o;
        o.name = name;
        o.owner = owner;
        ms = MethodsFor(*a, o, project);
    }
    if (ms.empty()) return false;
    struct Context {
        const std::vector<MethodInfo>& methods;
        CrystalSignatureBegin begin;
        CrystalSignaturePart parameter;
        void* output;
    } context{ms, begin, parameter, output};
    static constexpr CrystalSignatureOps ops{
        [](const void* data, size_t index) {
            const auto& method = static_cast<const Context*>(data)->methods[index];
            return CrystalSignatureRow{TextView(method.signature), TextView(method.doc), TextView(method.params)};
        },
        [](void* data, StrView label, StrView documentation) {
            const auto& state = *static_cast<const Context*>(data);
            state.begin(state.output, label, documentation);
        },
        [](void* data, StrView value) {
            const auto& state = *static_cast<const Context*>(data);
            state.parameter(state.output, value);
        },
    };
    *active_signature = crystal_lsp_render_signatures(ms.size(), commas, &ops, &context);
    *active_parameter = commas;
    return true;
}

}  // namespace

bool crystal_lsp_document_signatures(const StrList* lines, int line, int column, const CrystalProjectDefinitions* project,
                                     CrystalSignatureBegin begin, CrystalSignaturePart parameter, void* context,
                                     int* active_signature, int* active_parameter) {
    return EmitSignatures(CopyDocumentLines(lines), line, column, project,
                          begin, parameter, context, active_signature, active_parameter);
}

CrLspSignatureHelp CrLspSignatures(const std::vector<std::string>& lines, int line, int col, const CrProject* project) {
    CrLspSignatureHelp result;
    result.found = EmitSignatures(lines, line, col, project ? &project->defs : nullptr, [](void* data, StrView label, StrView documentation) {
        auto& row = static_cast<CrLspSignatureHelp*>(data)->signatures.emplace_back();
        row.label = NameView(label);
        row.documentation = NameView(documentation);
    }, [](void* data, StrView value) {
        static_cast<CrLspSignatureHelp*>(data)->signatures.back().params.emplace_back(NameView(value));
    }, &result, &result.active_signature, &result.active_param);
    return result;
}

// --- symbols, folds ----------------------------------------------------------------------------

namespace {

void EmitOutline(const std::vector<std::string>& lines, CrystalOutlineEmit emit, void* output) {
    const auto analysis = Analyze(lines);
    struct Context {
        const Analysis& analysis;
        CrystalOutlineEmit emit;
        void* output;
    } context{*analysis, emit, output};
    crystal_lsp_outline(analysis->defs.size(), [](const void* data, size_t index) {
        const auto& def = static_cast<const Context*>(data)->analysis.defs[index];
        const auto range = [](CrRange value) {
            return CrystalDiagRange{value.start_line, value.start_col, value.end_line, value.end_col};
        };
        return CrystalOutlineDefinition{TextView(def.kind), TextView(def.name), TextView(def.owner), TextView(def.signature),
                                        range(def.full_range), range(def.range), def.parent, def.class_method};
    }, [](void* data, CrystalOutlineSymbol symbol) {
        const auto& state = *static_cast<const Context*>(data);
        state.emit(state.output, symbol);
    }, &context);
}

}  // namespace

void crystal_lsp_document_outline(const StrList* lines, CrystalOutlineEmit emit, void* context) {
    EmitOutline(CopyDocumentLines(lines), emit, context);
}

std::vector<CrLspSymbol> CrLspSymbols(const std::vector<std::string>& lines) {
    std::vector<CrLspSymbol> out;
    EmitOutline(lines, [](void* data, CrystalOutlineSymbol symbol) {
        const auto range = [](CrystalDiagRange value) {
            return CrRange{value.start_line, value.start_col, value.end_line, value.end_col};
        };
        static_cast<std::vector<CrLspSymbol>*>(data)->push_back({
            std::string(NameView(symbol.name)), std::string(NameView(symbol.detail)),
            static_cast<CrLspSymbolKind>(symbol.kind), range(symbol.range), range(symbol.selection), symbol.parent,
        });
    }, &out);
    return out;
}

namespace {

void EmitFolds(const std::vector<std::string>& lines, CrystalFoldEmit emit, void* output) {
    const auto analysis = Analyze(lines);
    struct Context {
        const Analysis& analysis;
        const std::vector<std::string>& lines;
        CrystalFoldEmit emit;
        void* output;
    } context{*analysis, lines, emit, output};
    static constexpr CrystalFoldOps ops{
        [](const void* data, size_t index) {
            const auto& line = static_cast<const Context*>(data)->lines[index];
            return sv_make(line.data(), line.size());
        },
        [](const void* node) {
            const auto* n = static_cast<const Node*>(node);
            return CrystalFoldNode{static_cast<CrystalNodeKind>(n->kind), n->ternary};
        },
        [](const void* data, const void* node, int* start, int* end) {
            const auto range = static_cast<const Context*>(data)->analysis.NodeRange(static_cast<const Node*>(node));
            *start = range.start_line;
            *end = range.end_line;
        },
        [](const void* node, CrystalFoldVisit visit, void* data) {
            const auto* n = static_cast<const Node*>(node);
            const Node* children[] = {n->obj, n->exp, n->cond, n->then_, n->else_, n->body, n->target,
                                      n->value_node, n->left, n->right, n->block, n->block_arg, n->def_,
                                      n->ensure_, n->default_value};
            for (const auto* child : children) visit(data, child);
            for (const auto* child : n->exps) visit(data, child);
            for (const auto* child : n->exps2) visit(data, child);
            for (const auto* child : n->args) visit(data, child);
            for (const auto* child : n->named_args) visit(data, child->value_node);
            for (const auto& entry : n->entries) visit(data, entry.second);
            for (const auto& entry : n->named_entries) visit(data, entry.second);
        },
        [](void* data, int start, int end, bool comment) {
            const auto& state = *static_cast<const Context*>(data);
            state.emit(state.output, start, end, comment);
        },
    };
    crystal_lsp_folds(analysis->root, static_cast<int>(lines.size()), &ops, &context);
}

}  // namespace

void crystal_lsp_document_folds(const StrList* lines, CrystalFoldEmit emit, void* context) {
    EmitFolds(CopyDocumentLines(lines), emit, context);
}

std::vector<CrLspFold> CrLspFolds(const std::vector<std::string>& lines) {
    std::vector<CrLspFold> result;
    EmitFolds(lines, [](void* context, int start, int end, bool comment) {
        static_cast<std::vector<CrLspFold>*>(context)->push_back({start, end, comment ? "comment" : ""});
    }, &result);
    return result;
}

// --- navigation ---------------------------------------------------------------------------------

namespace {

bool EmitDefinition(const std::vector<std::string>& lines, int line, int col, const CrystalProjectDefinitions* project,
                    CrystalNavigationEmit emit, void* output) {
    const auto analysis = Analyze(lines);
    const auto target = TargetAt(*analysis, line, col);
    struct Context {
        const Analysis& analysis;
        const CrystalProjectDefinitions* project;
        const Target& target;
        std::vector<MethodInfo> methods;
        TypeInfo type;
    } context{*analysis, project, target, {}, {}};
    static constexpr CrystalDefinitionOps ops{
        [](void* data) {
            const auto& state = *static_cast<const Context*>(data);
            const auto& range = state.analysis.locals[static_cast<size_t>(state.target.local)].def_range;
            return CrystalDiagRange{range.start_line, range.start_col, range.end_line, range.end_col};
        },
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            state.methods = MethodsFor(state.analysis, ReadName(*state.target.name), state.project);
            return state.methods.size();
        },
        [](const void* data, size_t index) {
            const auto& method = static_cast<const Context*>(data)->methods[index];
            const auto& range = method.range;
            return CrystalTypeLookup{true, TextView(method.path),
                                     {range.start_line, range.start_col, range.end_line, range.end_col}};
        },
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            const auto& name = state.target.name->name;
            state.type = TypeFor(state.analysis, NameView(name.name), NameView(name.owner), state.project);
            const auto& range = state.type.range;
            return CrystalTypeLookup{state.type.found, TextView(state.type.path),
                                     {range.start_line, range.start_col, range.end_line, range.end_col}};
        },
    };
    const auto found = crystal_lsp_definition_target(static_cast<CrystalTargetKind>(target.kind),
        target.name ? &target.name->name : nullptr, &analysis->names, &ops, &context);
    if (!found.found) return false;
    emit(output, found.range, found.path);
    return true;
}

}  // namespace

bool crystal_lsp_document_definition(const StrList* lines, int line, int column, const CrystalProjectDefinitions* project,
                                     CrystalNavigationEmit emit, void* context) {
    return EmitDefinition(CopyDocumentLines(lines), line, column, project, emit, context);
}

CrLspLocation CrLspDefinition(const std::vector<std::string>& lines, int line, int col, const CrProject* project) {
    CrLspLocation result;
    result.found = EmitDefinition(lines, line, col, project ? &project->defs : nullptr, [](void* data, CrystalDiagRange range, StrView path) {
        auto& location = *static_cast<CrLspLocation*>(data);
        location.path = NameView(path);
        location.range = {range.start_line, range.start_col, range.end_line, range.end_col};
    }, &result);
    return result;
}

namespace {

CrystalLocalOccurrenceChain TargetLocals(const Analysis& analysis, const Target& target) {
    return target.kind == Target::Local ? analysis.locals[static_cast<size_t>(target.local)].occs
                                       : CrystalLocalOccurrenceChain{};
}

void EmitReferences(const std::vector<std::string>& lines, int line, int col,
                    CrystalReferenceEmit emit, void* context) {
    const auto analysis = Analyze(lines);
    const auto target = TargetAt(*analysis, line, col);
    crystal_lsp_collect_references(target.name ? &target.name->name : nullptr, &analysis->names,
        &analysis->local_occs, TargetLocals(*analysis, target), emit, context);
}

}  // namespace

void crystal_lsp_document_references(const StrList* lines, int line, int column,
                                     CrystalReferenceEmit emit, void* context) {
    EmitReferences(CopyDocumentLines(lines), line, column, emit, context);
}

std::vector<CrLspReference> CrLspReferences(const std::vector<std::string>& lines, int line, int col) {
    std::vector<CrLspReference> result;
    EmitReferences(lines, line, col, [](void* data, CrystalReference reference) {
        const auto& range = reference.range;
        static_cast<std::vector<CrLspReference>*>(data)->push_back({
            {range.start_line, range.start_col, range.end_line, range.end_col}, reference.definition, reference.write,
        });
    }, &result);
    return result;
}

namespace {

CrLspRenameTarget PrepareRename(const Analysis& analysis, const Target& target) {
    if (target.kind == Target::Local) {
        return {true, target.range, analysis.locals[static_cast<size_t>(target.local)].name};
    }
    if (target.kind != Target::Name) return {};
    CrystalDiagRange range;
    StrView placeholder;
    if (!crystal_lsp_prepare_named_rename(target.name->name, analysis.defs.size(),
            [](const void* data, size_t index) {
                const auto& def = static_cast<const Analysis*>(data)->defs[index];
                return CrystalRenameDefinition{sv_make(def.name.data(), def.name.size()),
                                               sv_make(def.kind.data(), def.kind.size())};
            }, &analysis, &range, &placeholder)) return {};
    return {true, {range.start_line, range.start_col, range.end_line, range.end_col},
            std::string(placeholder.ptr, placeholder.len)};
}

}  // namespace

CrLspRenameTarget CrLspPrepareRename(const std::vector<std::string>& lines, int line, int col) {
    const auto analysis = Analyze(lines);
    return PrepareRename(*analysis, TargetAt(*analysis, line, col));
}

bool crystal_lsp_document_prepare_rename(const StrList* lines, int line, int column,
                                        CrystalRenameEdit emit, void* context) {
    const auto target = CrLspPrepareRename(CopyDocumentLines(lines), line, column);
    if (!target.found) return false;
    const auto& range = target.range;
    emit(context, {range.start_line, range.start_col, range.end_line, range.end_col}, TextView(target.placeholder));
    return true;
}

namespace {

CrystalRenameStatus EmitRename(const std::vector<std::string>& lines, int line, int col, StrView requested,
                               CrystalRenameEdit emit, void* output) {
    const auto analysis = Analyze(lines);
    const auto target = TargetAt(*analysis, line, col);
    if (!PrepareRename(*analysis, target).found) return CRYSTAL_RENAME_NO_TARGET;
    struct Context {
        const std::vector<std::string>& lines;
        CrystalRenameEdit emit;
        void* output;
    } context{lines, emit, output};
    const bool valid = crystal_lsp_rename_edits(requested, target.name ? &target.name->name : nullptr,
        &analysis->names, &analysis->local_occs, TargetLocals(*analysis, target), lines.size(),
        [](const void* data, size_t index) { return TextView(static_cast<const Context*>(data)->lines[index]); },
        [](void* data, CrystalDiagRange range, StrView replacement) {
            const auto& state = *static_cast<const Context*>(data);
            state.emit(state.output, range, replacement);
        }, &context);
    return valid ? CRYSTAL_RENAME_OK : CRYSTAL_RENAME_INVALID_NAME;
}

}  // namespace

CrystalRenameStatus crystal_lsp_document_rename(const StrList* lines, int line, int column, StrView requested,
                                                CrystalRenameEdit emit, void* context) {
    return EmitRename(CopyDocumentLines(lines), line, column, requested, emit, context);
}

std::vector<CrLspTextEdit> CrLspRename(const std::vector<std::string>& lines, int line, int col,
                                     const std::string& new_name, std::string* error) {
    std::vector<CrLspTextEdit> edits;
    const auto status = EmitRename(lines, line, col, TextView(new_name), [](void* data, CrystalDiagRange range,
                                                                            StrView replacement) {
        static_cast<std::vector<CrLspTextEdit>*>(data)->push_back({
            {range.start_line, range.start_col, range.end_line, range.end_col}, std::string(NameView(replacement)),
        });
    }, &edits);
    if (status != CRYSTAL_RENAME_OK) {
        RenderedText message;
        crystal_lsp_rename_error(&message.text, status, TextView(new_name));
        *error = message.Copy();
    }
    return edits;
}

std::vector<CrLspTextEdit> CrLspFormat(const std::vector<std::string>& lines) {
    CrLspFormatEdit edit;
    const bool changed = crystal_lsp_format(lines.size(), [](const void* data, size_t index) {
        const auto& text = (*static_cast<const std::vector<std::string>*>(data))[index];
        return sv_make(text.data(), text.size());
    }, &lines, &edit);
    if (!changed) return {};
    struct Replacement {
        Str& text;
        ~Replacement() { str_free(&text); }
    } replacement{edit.replacement};
    CrLspTextEdit result;
    result.range.start_line = static_cast<int>(edit.start_line);
    result.range.end_line = static_cast<int>(edit.end_line);
    result.new_text.assign(replacement.text.ptr ? replacement.text.ptr : "", replacement.text.len);
    return {std::move(result)};
}

namespace {
StrView diagnostic_text(std::string_view text) { return sv_make(text.data(), text.size()); }

CrystalDiagRange diagnostic_range(CrRange range) {
    return {range.start_line, range.start_col, range.end_line, range.end_col};
}

std::string copy_diagnostic_text(StrView text) { return {text.ptr ? text.ptr : "", text.len}; }
}  // namespace

namespace {

void EmitDiagnostics(const std::vector<std::string>& lines, StrView path, CrystalDiagnosticEmit emit, void* context) {
    const auto analysis = Analyze(lines);
    const Analysis& a = *analysis;
    struct Diagnostics {
        const std::vector<std::string>& lines;
        const Analysis& analysis;
        CrystalDiagnosticEmit emit;
        void* context;
        std::exception_ptr error;
    } state{lines, a, emit, context, {}};
    static constexpr CrystalDiagOps ops{
        [](void* data, size_t i) { return diagnostic_text(static_cast<Diagnostics*>(data)->lines[i]); },
        [](void* data, size_t i) {
            const auto& [range, text] = static_cast<Diagnostics*>(data)->analysis.warnings[i];
            return CrystalDiagSite{diagnostic_range(range), diagnostic_text(text)};
        },
        [](void* data, size_t i) {
            const auto& scope = static_cast<Diagnostics*>(data)->analysis.scopes[i];
            return CrystalDiagScope{scope.parent, scope.has_macro,
                                    scope.kind == ScopeKind::Block || scope.kind == ScopeKind::Proc};
        },
        [](void* data, size_t i) {
            const Local& local = static_cast<Diagnostics*>(data)->analysis.locals[i];
            return CrystalDiagLocal{{diagnostic_range(local.def_range), diagnostic_text(local.name)},
                                    local.scope, local.occs.reads, local.bind_kind, local.is_param,
                                    local.is_block_param, local.abstract_owner};
        },
        [](void* data, size_t i) {
            const auto& [range, text] = static_cast<Diagnostics*>(data)->analysis.shadows[i];
            return CrystalDiagSite{diagnostic_range(range), diagnostic_text(text)};
        },
        [](void* data, size_t i) {
            return diagnostic_range(static_cast<Diagnostics*>(data)->analysis.unreachable_ranges[i]);
        },
        [](void* data, size_t i) {
            const auto& parsed = static_cast<Diagnostics*>(data)->analysis;
            const Node* node = parsed.require_nodes[i];
            return CrystalDiagSite{diagnostic_range(parsed.NodeRange(node)), diagnostic_text(node->value)};
        },
        [](const char* file) {
            struct stat status;
            return ::stat(file, &status) == 0;
        },
        [](const char* file) {
            std::error_code ec;
            return std::filesystem::is_directory(file, ec);
        },
        [](void* data, CrystalDiagnostic diagnostic) {
            auto& context = *static_cast<Diagnostics*>(data);
            if (context.error) return;
            try {
                context.emit(context.context, diagnostic);
            } catch (...) {
                context.error = std::current_exception();
            }
        },
    };
    CrystalDiagInput input{lines.size(), a.warnings.size(), a.scopes.size(), a.locals.size(), a.shadows.size(),
                           a.unreachable_ranges.size(), a.require_nodes.size(), a.ok,
                           a.error_line, a.error_col, diagnostic_text(a.error)};
    crystal_lsp_diagnostics(input, path, &ops, &state);
    if (state.error) std::rethrow_exception(state.error);
}

}  // namespace

void crystal_lsp_document_diagnostics(const StrList* lines, StrView path, CrystalDiagnosticEmit emit, void* context) {
    EmitDiagnostics(CopyDocumentLines(lines), path, emit, context);
}

std::vector<CrLspDiagnostic> CrLspDiagnostics(const std::vector<std::string>& lines, const std::string& path) {
    std::vector<CrLspDiagnostic> output;
    EmitDiagnostics(lines, TextView(path), [](void* data, CrystalDiagnostic diagnostic) {
        const auto& range = diagnostic.range;
        static_cast<std::vector<CrLspDiagnostic>*>(data)->push_back({
            {range.start_line, range.start_col, range.end_line, range.end_col},
            static_cast<CrLspSeverity>(diagnostic.severity), copy_diagnostic_text(diagnostic.code),
            copy_diagnostic_text(diagnostic.message), diagnostic.unnecessary,
        });
    }, &output);
    return output;
}

std::string CrLspFormatDiagnostic(const std::string& path, const CrLspDiagnostic& diagnostic) {
    struct Text {
        Str value{};
        ~Text() { str_free(&value); }
    } text;
    crystal_lsp_format_diagnostic(&text.value, diagnostic_text(path),
        {diagnostic_range(diagnostic.range), static_cast<CrystalDiagSeverity>(diagnostic.severity),
         diagnostic_text(diagnostic.code), diagnostic_text(diagnostic.message), diagnostic.unnecessary});
    return copy_diagnostic_text(str_view(&text.value));
}

bool CrLspDiagnosticFails(const CrLspDiagnostic& diagnostic) {
    return crystal_lsp_diagnostic_fails(static_cast<CrystalDiagSeverity>(diagnostic.severity));
}
