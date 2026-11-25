#pragma once

// `.pl` is both Perl's and Prolog's extension (datamunge has examples/perl/
// *.pl and examples/prolog/*.pl side by side). PlDialect reads the start of a
// file and names its language: Perl by default, Prolog only on clear
// evidence -- a `swipl`/`prolog` #! line, or `:-` directives and clauses with
// no Perl statement before them. One place to extend when another language
// claims the extension: mep-perl-lsp (its workspace index skips Prolog
// files, and a Prolog document gets no Perl diagnostics), mep.format_perl
// and mep.pl_dialect (lua_env.cpp; the Perl UI mode and the LSP attach use
// it, after the Lua-side mep.pl_dialect_detectors), mep-prolog-lsp (its
// index takes only the Prolog .pl files), the grammar a .pl is highlighted
// with (main.cpp's mep.syntax_filetype: 'prolog'), the formatter, run and
// org-babel keys, and gc's comment marker (editor.cpp's CommentFiletypeOf).

#include <cctype>
#include <string_view>

/** @brief "perl" or "prolog": the language of a .pl/.pm/.t file from its first few kilobytes. */
inline const char *PlDialect(std::string_view text) {
    if (text.size() > 8192) text = text.substr(0, 8192);
    int prolog = 0, perl = 0;
    size_t pos = 0;
    bool first = true;
    bool in_pod = false;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (first && line.size() > 2 && line[0] == '#' && line[1] == '!') {
            first = false;
            if (line.find("perl") != std::string_view::npos) return "perl";
            if (line.find("swipl") != std::string_view::npos || line.find("prolog") != std::string_view::npos ||
                line.find("gprolog") != std::string_view::npos) {
                return "prolog";
            }
            continue;
        }
        first = false;
        if (line.size() >= 2 && line[0] == '=' && std::isalpha(static_cast<unsigned char>(line[1]))) {
            in_pod = line.substr(0, 4) != "=cut";
            perl += 2;
            continue;
        }
        if (in_pod) continue;
        size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
        const std::string_view s = line.substr(i);
        if (s.empty()) continue;
        if (s[0] == '%' && (s.size() == 1 || s[1] == ' ' || s[1] == '\t' || s[1] == '%' || s[1] == '!')) {
            // a Prolog comment (`%name` would be a Perl hash)
            prolog++;
            continue;
        }
        if (s[0] == '#') continue;
        if (i == 0 && s.size() >= 2 && s[0] == ':' && s[1] == '-') {
            prolog += 3;
            continue;
        }
        // A clause head: name(...) :- or name :-
        if (i == 0 && std::islower(static_cast<unsigned char>(s[0])) && s.find(":-") != std::string_view::npos &&
            s.find('$') == std::string_view::npos && s.find(';') == std::string_view::npos) {
            prolog += 2;
            continue;
        }
        auto starts = [&](std::string_view w) {
            return s.size() >= w.size() && s.substr(0, w.size()) == w &&
                   (s.size() == w.size() || !(std::isalnum(static_cast<unsigned char>(s[w.size()])) || s[w.size()] == '_'));
        };
        if (starts("use") || starts("my") || starts("our") || starts("sub") || starts("package") || starts("print") ||
            starts("require") || starts("local") || starts("BEGIN") || starts("__END__") || starts("__DATA__") ||
            s[0] == '$' || s[0] == '@') {
            perl += 2;
            continue;
        }
        if (s.back() == ';' || s.back() == '{' || s.back() == '}') perl++;
        if (perl + prolog > 40) break;
    }
    return prolog > perl ? "prolog" : "perl";
}
