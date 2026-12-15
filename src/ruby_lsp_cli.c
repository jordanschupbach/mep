#include "ruby_lsp_wire.h"

#include "base/fs.h"

#include <stdio.h>

static Str absolute(StrView path) {
    if (path_is_absolute(path)) return str_from(path);
    Str cwd = {0}, result = {0};
    if (fs_cwd(&cwd)) result = path_join(str_view(&cwd), path);
    str_free(&cwd);
    return result;
}

static Str read_stdin(void) {
    Str source = {0};
    char chunk[8192];
    size_t size;
    while ((size = fread(chunk, 1, sizeof(chunk), stdin)) > 0) str_append_n(&source, chunk, size);
    return source;
}

static int lint(int argc, char **argv) {
    bool failed = false, unreadable = false;
    for (int i = 0; i < argc || i == 0; ++i) {
        const char *file = argc ? argv[i] : "-";
        StrView name = sv_from_cstr(file);
        bool input = sv_eq_cstr(name, "-");
        Str source = {0}, path = {0};
        if (input) {
            source = read_stdin();
        } else {
            if (!fs_read_file(file, &source)) {
                fprintf(stderr, "mep-ruby-lsp: cannot read %s\n", file);
                unreadable = true;
                str_free(&source);
                continue;
            }
            path = absolute(name);
        }
        RubyWireDocument *doc = ruby_wire_document_new(str_view(&path), str_view(&source));
        Str diagnostics = {0};
        if (ruby_wire_lint(doc, name, &diagnostics)) failed = true;
        fputs(str_cstr(&diagnostics), stdout);
        str_free(&diagnostics);
        ruby_wire_document_free(doc);
        str_free(&source);
        str_free(&path);
    }
    return unreadable ? 2 : failed ? 1 : 0;
}

static StrView flag_value(StrView arg, StrView flag, int *i, int argc, char **argv) {
    if (sv_eq(arg, flag) && *i + 1 < argc) return sv_from_cstr(argv[++*i]);
    if (arg.len > flag.len && sv_starts_with(arg, flag)) return sv_tail(arg, flag.len);
    return (StrView){0};
}

static void add_require(Str *requires, StrView target) {
    str_append_cstr(requires, "require '");
    str_append(requires, target);
    str_append_cstr(requires, "'\n");
}

static int doc(int argc, char **argv) {
    StrView name = {0}, context = {0};
    Str includes = {0}, requires = {0};
    for (int i = 0; i < argc; ++i) {
        StrView arg = sv_from_cstr(argv[i]);
        StrView value = flag_value(arg, SV_LIT("-I"), &i, argc, argv);
        if (value.len) {
            Str path = absolute(value);
            str_append_cstr(&includes, " -I ");
            str_append(&includes, str_view(&path));
            str_free(&path);
            continue;
        }
        value = flag_value(arg, SV_LIT("-r"), &i, argc, argv);
        if (value.len) {
            add_require(&requires, value);
        } else if (sv_eq_cstr(arg, "--file") && i + 1 < argc) {
            Str path = absolute(sv_from_cstr(argv[++i]));
            add_require(&requires, str_view(&path));
            str_free(&path);
        } else if (sv_eq_cstr(arg, "--context") && i + 1 < argc) {
            context = sv_from_cstr(argv[++i]);
        } else if (!name.len) {
            name = arg;
        }
    }

    int status = 2;
    if (!name.len) {
        fputs("usage: mep-ruby-lsp --doc NAME [-I DIR]... [-r LIB]... [--file FILE]... [--context FILE]\n", stderr);
    } else {
        Str source = {0};
        if (includes.len) {
            str_append_cstr(&source, "# CMD: ruby");
            str_append(&source, str_view(&includes));
            str_push(&source, '\n');
        }
        Str path = absolute(context.len ? context : SV_LIT("(irb)"));
        if (context.len) {
            Str text = {0};
            if (fs_read_file(context.ptr, &text)) {
                str_append(&source, str_view(&text));
                str_push(&source, '\n');
            }
            str_free(&text);
        }
        str_append(&source, str_view(&requires));
        RubyWireDocument *document = ruby_wire_document_new(str_view(&path), str_view(&source));
        Str markdown = ruby_wire_doc_for(document, name);
        if (markdown.len) {
            printf("%s\n", str_cstr(&markdown));
            status = 0;
        } else {
            fprintf(stderr, "mep-ruby-lsp: no documentation for %s\n", name.ptr);
            status = 1;
        }
        str_free(&markdown);
        ruby_wire_document_free(document);
        str_free(&path);
        str_free(&source);
    }
    str_free(&requires);
    str_free(&includes);
    return status;
}

int ruby_wire_cli(int argc, char **argv) {
    StrView option = sv_from_cstr(argv[1]);
    if (sv_eq_cstr(option, "--lint")) return lint(argc - 2, argv + 2);
    if (sv_eq_cstr(option, "--doc")) return doc(argc - 2, argv + 2);
    if (sv_eq_cstr(option, "--help") || sv_eq_cstr(option, "-h")) {
        fputs("usage: mep-ruby-lsp                  run the language server on stdio\n"
              "       mep-ruby-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
              "       mep-ruby-lsp --doc NAME [-I DIR]... [-r LIB]... [--file FILE]... [--context FILE]\n"
              "                                     NAME's YARD docs (Foo, Foo::Bar, Foo#meth, Foo.meth, meth)\n", stdout);
        return 0;
    }
    fprintf(stderr, "mep-ruby-lsp: unknown argument %s (try --help)\n", argv[1]);
    return 2;
}
