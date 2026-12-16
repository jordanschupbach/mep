#ifndef MEP_BASH_PARSE_H
#define MEP_BASH_PARSE_H

#include "bash_parse_source.h"

#include "base/arena_array.h"
#include "base/str.h"

// A Bash parser for mep's own Bash language server (bash_lsp.h). Written
// from the Bash 5.3 manual and parse.y's grammar, not from tree-sitter's:
// the server's syntax diagnostics are meant to agree with `bash -n`, and a
// tree-sitter grammar's error recovery is not bash's (it reads some valid
// scripts as errors and some broken ones as fine).
//
// It reads; it never runs anything. Aliases are not expanded (bash -n
// does not expand them either), extglob is always on (a script that uses
// it turns it on, and a parser cannot know), and arithmetic is checked
// only for balanced parentheses (bash checks it at run time).
//
// Positions are 0-based lines and 0-based byte columns; ranges are
// end-exclusive.

typedef struct BashArithRef BashArithRef;
typedef struct BashArith BashArith;
typedef struct BashWordPart BashWordPart;
typedef struct BashWord BashWord;
typedef struct BashRedirect BashRedirect;
typedef struct BashAssignment BashAssignment;
typedef struct BashCaseItem BashCaseItem;
typedef struct BashCondTerm BashCondTerm;
typedef struct BashCommand BashCommand;
typedef struct BashPipeline BashPipeline;
typedef struct BashAndOr BashAndOr;
typedef struct BashList BashList;
typedef struct BashComment BashComment;
typedef struct BashParseError BashParseError;
typedef struct BashParseResult BashParseResult;

typedef ARRAY(BashArithRef) BashArithRefs;
typedef ARRAY(BashWordPart) BashWordParts;
typedef ARRAY(BashWord) BashWords;
typedef ARRAY(BashRedirect) BashRedirects;
typedef ARRAY(BashAssignment) BashAssignments;
typedef ARRAY(BashList *) BashLists;
typedef ARRAY(BashArith) BashAriths;
typedef ARRAY(BashCaseItem) BashCaseItems;
typedef ARRAY(BashCommand) BashCommands;
typedef ARRAY(BashCondTerm) BashCondTerms;
typedef ARRAY(BashRange) BashRanges;
typedef ARRAY(StrView) BashStrings;
typedef ARRAY(BashPipeline) BashPipelines;
typedef ARRAY(BashAndOr) BashAndOrs;
typedef ARRAY(BashComment) BashComments;
typedef ARRAY(BashParseError) BashParseErrors;

// A variable named in arithmetic: `i` in `$((i + 1))`, `n` in `a[n]`.
struct BashArithRef {
    StrView name;
    BashRange range;
    bool assigned; // `x = 1`, `x += 2`, `x++`, `--x`
};

struct BashArith {
    BashRange range; // the expression text, without the delimiters
    StrView text;
    BashArithRefs refs;
    BashWordParts parts; // the $-expansions inside it
};

typedef enum {
    BASH_PART_LITERAL,       // unquoted text, escapes and globs included as written
    BASH_PART_SINGLE_QUOTED, // '...'
    BASH_PART_ANSI_C,        // $'...'
    BASH_PART_DOUBLE_QUOTED, // "..." -- `parts` holds what is inside
    BASH_PART_LOCALE,        // $"..." -- `parts` holds what is inside
    BASH_PART_PARAM,         // $x, ${...}
    BASH_PART_COMMAND_SUB,   // $(...), `...`, ${ ...; } (bash 5.3)
    BASH_PART_ARITH_SUB,     // $((...)), $[...]
    BASH_PART_PROCESS_SUB,   // <(...), >(...)
    BASH_PART_EXT_GLOB,      // ?(...) *(...) +(...) @(...) !(...)
} BashPartKind;

struct BashWordPart {
    BashPartKind kind;
    BashRange range;
    StrView text; // the source text of the whole part
    bool quoted;  // inside double quotes (or a quoted here-document body's sense: not split)

    // Param: `name` is a variable name, positional digits, or one of
    // @ * # ? - $ ! 0 _.
    StrView name;
    BashRange name_range;
    bool braced;
    bool indirect; // ${!x}, ${!prefix*}
    bool length;   // ${#x}
    bool has_subscript;
    StrView subscript;         // ${a[...]}: the raw index ("@", "*", "i+1", "key")
    BashArith subscript_arith; // the index read as arithmetic (unused for "@"/"*")
    StrView op;                // "", ":-", "-", ":=", "=", ":+", "+", ":?", "?", "#", "##", "%", "%%",
                               // "/", "//", "/#", "/%", "^", "^^", ",", ",,", ":", "@" (transform), "~", "~~"
    BashWords args;            // the operator's words: ${x:-a}, ${x/pat/rep}, ${x:o:l}

    // DoubleQuoted, Locale: the parts inside the quotes.
    BashWordParts parts;

    // CommandSub, ProcessSub: the commands inside.
    BashList *body;
    bool backquoted;

    // ArithSub.
    BashArith arith;
};

struct BashWord {
    BashRange range;
    StrView text; // the source text
    BashWordParts parts;
};

/** @brief The word's text with quotes removed, when it is all literal (no expansions); otherwise false. */
bool bash_word_literal(Arena *arena, const BashWord *word, StrView *out);

struct BashRedirect {
    BashRange range;
    StrView op; // <, >, >>, >|, <>, <&, >&, &>, &>>, <<, <<-, <<<
    StrView fd; // "", "2", or "{name}"
    BashRange fd_range;
    BashWord target; // the file, descriptor, here-string word, or here-document delimiter
    // Here-documents.
    bool heredoc;
    bool heredoc_quoted; // the delimiter was quoted: the body is literal
    StrView delimiter;
    BashRange body_range;     // the body lines, the delimiter line excluded
    BashWordParts body_parts; // the expansions in an unquoted body
    bool unterminated;
    int heredoc_id; // the parser's own bookkeeping
};

struct BashAssignment {
    BashRange range;
    StrView name;
    BashRange name_range;
    bool has_subscript;
    StrView subscript;
    BashArith subscript_arith;
    bool append;   // +=
    bool is_array; // name=( ... )
    BashWord value;
    BashWords elements; // array elements, `[k]=v` written as one word
    // An argument of declare/typeset/local/export/readonly (`local x=1`),
    // rather than an assignment prefixing a command (`LANG=C sort`). Such
    // arguments are also in the command's `words`.
    bool declaration;
};

typedef enum {
    BASH_CMD_SIMPLE,
    BASH_CMD_SUBSHELL, // ( list )
    BASH_CMD_GROUP,    // { list; }
    BASH_CMD_IF,
    BASH_CMD_WHILE,
    BASH_CMD_UNTIL,
    BASH_CMD_FOR, // for name [in words]; do list; done
    BASH_CMD_SELECT,
    BASH_CMD_FOR_ARITH, // for (( init; test; step )); do list; done
    BASH_CMD_CASE,
    BASH_CMD_FUNCTION,
    BASH_CMD_COND,  // [[ expr ]]
    BASH_CMD_ARITH, // (( expr ))
    BASH_CMD_COPROC,
} BashCommandKind;

struct BashCaseItem {
    BashRange range;
    BashWords patterns;
    BashList *body;
    StrView terminator; // ";;", ";&", ";;&", or "" for the last item
};

// One element of a [[ ]] expression, in source order.
typedef enum {
    BASH_TERM_WORD,
    BASH_TERM_UNARY_OP,
    BASH_TERM_BINARY_OP,
    BASH_TERM_NOT,
    BASH_TERM_AND,
    BASH_TERM_OR,
    BASH_TERM_OPEN,
    BASH_TERM_CLOSE
} BashTermKind;
struct BashCondTerm {
    BashTermKind kind;
    BashWord word; // for Word; for operators, the operator's text in `word.text`
    bool pattern;  // the right side of == / != (a pattern) or =~ (a regex)
};

struct BashCommand {
    BashCommandKind kind;
    BashRange range;
    BashRedirects redirects;

    // Simple: assignments first, then the words (words[0] is the command name).
    BashAssignments assignments;
    BashWords words;

    // Compound bodies, in source order. If: cond, then, [cond, then]..., [else];
    // While/Until: cond, body; For/Select/ForArith: body; Subshell/Group: body.
    BashLists bodies;
    bool has_else;

    // For/Select.
    StrView var;
    BashRange var_range;
    bool has_in;
    BashWords items;

    // ForArith (three parts), Arith (one).
    BashAriths ariths;

    // Case.
    BashWord subject;
    BashCaseItems case_items;

    // Function: name, and its body as sub[0]. Coproc: the command as sub[0].
    StrView name;
    BashRange name_range;
    bool function_keyword;
    BashCommands sub;

    // Cond.
    BashCondTerms cond;

    // The reserved words and braces that frame the command (if/then/fi,
    // do/done, {/}, case/in/esac, ...), for indentation and folding.
    BashRanges keywords;
};

struct BashPipeline {
    BashRange range;
    bool negated; // ! pipeline
    bool timed;   // time pipeline
    BashCommands commands;
    BashStrings ops; // between commands: "|" or "|&"
};

struct BashAndOr {
    BashRange range;
    BashPipelines pipelines;
    BashStrings ops;    // between pipelines: "&&" or "||"
    StrView terminator; // ";", "&", "\n", or "" (end of input / closing keyword)
    BashRange terminator_range;
};

struct BashList {
    BashRange range;
    BashAndOrs items;
};

struct BashComment {
    BashRange range;
    StrView text; // including the `#`
};

struct BashParseError {
    BashRange range;
    StrView code;    // "syntax-error", "unexpected-eof", "unterminated-heredoc"
    StrView message; // bash's wording where bash has one
    bool warning;    // a here-document delimited by end of file: bash warns and carries on
};

struct BashParseResult {
    Arena arena; // Owns all nodes and source text.
    BashList program;
    BashComments comments;
    // The first syntax error, as bash reports it (bash stops there), plus any
    // warnings. After an error the parser resynchronizes at the next line and
    // keeps reading, so the rest of the file still has a tree to analyze.
    BashParseErrors errors;
    bool has_syntax_error;
    // The lines of here-document bodies (and their delimiter lines), which a
    // formatter must leave alone.
    BashRanges heredoc_bodies;
};

// Input and results have independent lifetimes. Release the tree as a unit.
BashParseResult bash_parse(StrView source);
void bash_parse_free(BashParseResult *tree);

typedef struct {
    void *context;
    // Returning false skips the command's children.
    bool (*command)(void *, const BashCommand *, const BashCommand *enclosing_function);
    void (*part)(void *, const BashWordPart *, const BashCommand *enclosing_function);
    void (*arith_ref)(void *, const BashArithRef *, const BashCommand *enclosing_function);
} BashVisitor;
void bash_walk_command(const BashCommand *cmd, BashVisitor visitor, const BashCommand *enclosing_function);
void bash_walk(const BashList *list, BashVisitor visitor);
#endif
