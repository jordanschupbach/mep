// mep's C# formatter: Format() -- parse, run Roslyn's engine (the port in
// csharp_format_engine.cpp and friends), proof-read. See csharp_format.h.

#include "csharp_format.h"

#include "csharp_format_driver.h"
#include "csharp_format_internal.h"

namespace csfmt {

namespace {

const CsFormatProofOps proof_ops{
    [](const void* data) {
        const auto& node = *static_cast<const Node*>(data);
        const auto text = node.IsToken() ? node.green->Text_() : U16View();
        return CsFormatProofNode{static_cast<CsSyntaxKind>(node.Kind()), node.IsToken(), node.IsMissing(),
                                 node.children.size(), node.leading.size(), node.trailing.size(),
                                 {text.data(), text.size()}};
    },
    [](const void* data, size_t index) -> const void* {
        return static_cast<const Node*>(data)->children[index];
    },
    [](const void* data) { return static_cast<const Node*>(data)->Span().start; },
    [](const void* tree, const void* token, bool trailing, size_t index) {
        const auto& node = *static_cast<const Node*>(token);
        const auto& trivia = (trailing ? node.trailing : node.leading)[index];
        const auto text = U16View(static_cast<const csharp::SyntaxTree*>(tree)->Text16()).substr(
            static_cast<size_t>(trivia.position), static_cast<size_t>(trivia.green->full_width));
        return CsFormatProofTrivia{static_cast<CsSyntaxKind>(trivia.Kind()), {text.data(), text.size()}};
    },
    [](const void* tree) { return static_cast<const csharp::SyntaxTree*>(tree)->Diagnostics().size(); },
    [](const void* tree, size_t index) {
        const auto& diagnostic = static_cast<const csharp::SyntaxTree*>(tree)->Diagnostics()[index];
        return CsFormatProofDiagnostic{static_cast<int>(diagnostic.code), diagnostic.span.start};
    },
};

}  // namespace

extern "C" bool cs_format_parse_body(const CsFormatInput* input, const CsFormatOptions* opts, Str* output, int* error_line) {
    const std::string_view body = input->body.len ? std::string_view(input->body.ptr, input->body.len) : std::string_view();
    std::unique_ptr<csharp::SyntaxTree> tree = csharp::SyntaxTree::ParseUtf16(csharp::ToUtf16(body));
    LineOptions lo;
    lo.use_tabs = opts->use_tabs;
    lo.tab_size = input->tab_size;
    lo.indentation_size = input->indent_size;
    lo.new_line = csharp::ToUtf16(std::string_view(input->new_line.ptr, input->new_line.len));

    Tree t(tree.get());
    Rules rules(t);
    U16 formatted = FormatTree(t, rules, lo);

    if (opts->verify) {
        std::unique_ptr<csharp::SyntaxTree> again = csharp::SyntaxTree::ParseUtf16(formatted);
        int pos = 0;
        if (!cs_format_verify(&proof_ops, tree.get(), tree->Root(), again.get(), again->Root(), &pos)) {
            int line = 0, col = 0;
            tree->LineCol(pos, &line, &col);
            *error_line = line + 1;
            return false;
        }
    }

    const auto utf8 = csharp::ToUtf8(formatted);
    str_append_n(output, utf8.data(), utf8.size());
    return true;
}

Result Format(std::string_view src, const Options &opts) {
    const CsFormatOptions options{sv_make(opts.new_line.data(), opts.new_line.size()),
                                  opts.tab_size, opts.indent_size, opts.use_tabs, opts.verify};
    CsFormatResult result{};
    const std::unique_ptr<Str, decltype(&str_free)> text_owner(&result.text, str_free);
    bool ok = cs_format_source(sv_make(src.data(), src.size()), &options, &result);
    return {ok, std::string(str_cstr(&result.text), result.text.len), result.error ? result.error : "", result.error_line};
}

}  // namespace csfmt
