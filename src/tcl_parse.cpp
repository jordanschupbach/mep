// Tcl's parser: see tcl_parse.h.
//
// A port of Tcl 8.6.16's generic/tclParse.c, generic/tclCompExpr.c
// (ParseExpr, ParseLexeme), generic/tclStrToD.c (TclParseNumber's scanner)
// and generic/tclUtil.c (TclFindElement), which carry this notice:
//
// This software is copyrighted by the Regents of the University of
// California, Sun Microsystems, Inc., Scriptics Corporation, ActiveState
// Corporation and other parties.  The following terms apply to all files
// associated with the software unless explicitly disclaimed in
// individual files.
//
// The authors hereby grant permission to use, copy, modify, distribute,
// and license this software and its documentation for any purpose, provided
// that existing copyright notices are retained in all copies and that this
// notice is included verbatim in any distributions. No written agreement,
// license, or royalty fee is required for any of the authorized uses.
// Modifications to this software may be copyrighted by their authors
// and need not follow the licensing terms described here, provided that
// the new terms are clearly indicated on the first page of each file where
// they apply.
//
// IN NO EVENT SHALL THE AUTHORS TCL_PARSE_OR DISTRIBUTORS BE LIABLE TO ANY PARTY
// FOR DIRECT, INDIRECT, SPECIAL, INCIDENTAL, TCL_PARSE_OR CONSEQUENTIAL DAMAGES
// ARISING OUT OF THE USE OF THIS SOFTWARE, ITS DOCUMENTATION, TCL_PARSE_OR ANY
// DERIVATIVES THEREOF, EVEN IF THE AUTHORS HAVE BEEN ADVISED OF THE
// POSSIBILITY OF SUCH DAMAGE.
//
// THE AUTHORS TCL_PARSE_AND DISTRIBUTORS SPECIFICALLY DISCLAIM ANY WARRANTIES,
// INCLUDING, BUT TCL_PARSE_NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE, TCL_PARSE_AND NON-INFRINGEMENT.  THIS SOFTWARE
// IS PROVIDED ON AN "AS IS" BASIS, TCL_PARSE_AND THE AUTHORS TCL_PARSE_AND DISTRIBUTORS HAVE
// NO OBLIGATION TO PROVIDE MAINTENANCE, SUPPORT, UPDATES, ENHANCEMENTS, TCL_PARSE_OR
// MODIFICATIONS.
//
// GOVERNMENT USE: If you are acquiring this software on behalf of the
// U.S. government, the Government shall have only "Restricted Rights"
// in the software and related documentation as defined in the Federal
// Acquisition Regulations (FARs) in Clause 52.227.19 (c) (2).  If you
// are acquiring the software on behalf of the Department of Defense, the
// software shall be classified as "Commercial Computer Software" and the
// Government shall have only "Restricted Rights" as defined in Clause
// 252.227-7014 (b) (3) of DFARs.  Notwithstanding the foregoing, the
// authors grant the U.S. Government and others acting in its behalf
// permission to use and distribute the software in accordance with the
// terms specified in this license.
#include "tcl_parse.h"

#include "base/cxx_shim.h"
#include "tcl_parse_scan.h"

#include <memory>

namespace tclparse {

namespace {

void ProjectCommand(const TclParseCommand &parsed, Command *out) {
    out->comment_start = parsed.comment_start;
    out->comment_size = parsed.comment_size;
    out->command_start = parsed.command_start;
    out->command_size = parsed.command_size;
    out->num_words = parsed.num_words;
    out->term = parsed.term;
    out->tokens.clear();
    if (parsed.tokens.len)
        out->tokens.assign(parsed.tokens.items, parsed.tokens.items + parsed.tokens.len);
}

}  // namespace

bool IsBareword(char c) { return tcl_parse_is_bareword(c); }

bool IsSpace(char c) { return (tcl_parse_char_type(c) & TCL_PARSE_TYPE_SPACE) || c == '\n'; }

int ParseBackslash(std::string_view text, int pos, int end, std::string *out) {
    if (!out) return tcl_parse_backslash(mepc::sv(text), end, pos, end - pos, nullptr);
    mepc::OwnedStr decoded;
    const int count = tcl_parse_backslash(mepc::sv(text), end, pos, end - pos, decoded.get());
    out->append(decoded.str());
    return count;
}

bool ParseCommand(std::string_view text, int start, int end, bool nested, Command *out, Error *err) {
    const char *message = nullptr;
    TclParseState state{mepc::sv(text), end, nullptr, &message, 0, 0, false};
    TclParseCommand parsed{};
    const bool ok = tcl_parse_command(&state, start, end - start, nested, &parsed);
    const std::unique_ptr<TclParseToken, decltype(&free)> tokens(parsed.tokens.items, free);
    ProjectCommand(parsed, out);
    if (!ok) {
        if (message && !err->failed) {
            err->failed = true;
            err->message = message;
        }
        err->pos = state.term;
        err->incomplete = state.incomplete;
    }
    return ok;
}

Script ParseScript(std::string_view text, int start, int end, bool nested) {
    struct ScriptStorage {
        TclParseScript script{};
        ~ScriptStorage() { tcl_parse_script_free(&script); }
    } storage;
    tcl_parse_script(mepc::sv(text), start, end, nested, &storage.script);
    const TclParseScript &parsed = storage.script;
    Script result;
    result.end = parsed.end;
    result.commands.resize(parsed.commands.len);
    for (size_t i = 0; i < parsed.commands.len; ++i)
        ProjectCommand(parsed.commands.items[i], &result.commands[i]);
    if (parsed.message)
        result.error = {true, parsed.message, parsed.error_pos, parsed.incomplete};
    return result;
}

int ParseNumber(std::string_view text, int pos, int end, bool *is_double) {
    return tcl_parse_number(mepc::sv(text), pos, end, is_double);
}

bool IsBooleanString(std::string_view text) {
    return tcl_parse_boolean(mepc::sv(text));
}

ExprResult ParseExpr(std::string_view text, int start, int end) {
    struct ExprStorage {
        TclParseExpr expr{};
        ~ExprStorage() { tcl_parse_expr_free(&expr); }
    } storage;
    tcl_parse_expr(mepc::sv(text), start, end, &storage.expr);
    const TclParseExpr &parsed = storage.expr;
    ExprResult result;
    if (parsed.tokens.len)
        result.tokens.assign(parsed.tokens.items, parsed.tokens.items + parsed.tokens.len);
    for (size_t i = 0; i < parsed.functions.len; ++i)
        result.functions.push_back({parsed.functions.items[i].start, parsed.functions.items[i].size});
    for (size_t i = 0; i < parsed.literals.len; ++i)
        result.literals.push_back({parsed.literals.items[i].start, parsed.literals.items[i].size});
    if (parsed.failed)
        result.error = {true, std::string(str_cstr(&parsed.message), parsed.message.len),
                        parsed.error_pos, parsed.incomplete};
    return result;
}

bool SplitList(std::string_view text, int start, int end, std::vector<ListElem> *out, Error *err) {
    struct ListStorage {
        TclParseListElements list{};
        ~ListStorage() { std::free(list.items); }
    } storage;
    mepc::OwnedStr message;
    int position = 0;
    const bool ok = tcl_parse_split_list(mepc::sv(text), start, end, &storage.list, message.get(), &position);
    if (storage.list.len) out->insert(out->end(), storage.list.items, storage.list.items + storage.list.len);
    if (!ok) {
        err->failed = true;
        err->message = message.str();
        err->pos = position;
    }
    return ok;
}

std::string ElementValue(std::string_view text, const ListElem &element) {
    mepc::OwnedStr output;
    tcl_parse_element_value(mepc::sv(text), &element, output.get());
    return output.str();
}

bool WordLiteral(std::string_view text, const std::vector<Token> &tokens, size_t word, std::string *out) {
    if (word >= tokens.size()) return false;
    const Token &w = tokens[word];
    if (w.type == TokType::ExpandWord) return false;
    mepc::OwnedStr decoded;
    const bool ok = tcl_parse_word_literal(mepc::sv(text), tokens.data(), tokens.size(), word, decoded.get());
    *out = decoded.str();
    return ok;
}

}  // namespace tclparse
