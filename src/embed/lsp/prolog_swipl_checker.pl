
mep_lint_main :-
    current_prolog_flag(argv, Argv),
    last(Argv, File),
    current_prolog_flag(home, Home),
    catch(setup_call_cleanup(open(File, read, In, [encoding(utf8)]),
                             mep_lint_check(In, Home, 0),
                             close(In)),
          E, (print_message(error, E), halt(2))),
    halt(0).
mep_lint_check(In, Home, N) :-
    N < 50,
    catch(read_term(In, T, [module(mep_lint), syntax_errors(error)]), E, true),
    !,
    (   nonvar(E) -> mep_lint_report(E), N1 is N + 1, mep_lint_check(In, Home, N1)
    ;   T == end_of_file -> true
    ;   mep_lint_directive(T, In, Home), mep_lint_check(In, Home, N)
    ).
mep_lint_check(_, _, _).
mep_lint_directive((:- D), In, Home) :- !, catch(mep_lint_decl(D, In, Home), _, true).
mep_lint_directive(_, _, _).
mep_lint_decl(op(P, T, N), _, _) :- !, op(P, T, mep_lint:N).
mep_lint_decl(module(_, Es), _, _) :- !, forall(member(op(P, T, N), Es), op(P, T, mep_lint:N)).
mep_lint_decl(use_module(Spec), _, Home) :- !, mep_lint_trusted(Spec, Home), mep_lint:use_module(Spec).
mep_lint_decl(use_module(Spec, I), _, Home) :- !, mep_lint_trusted(Spec, Home), mep_lint:use_module(Spec, I).
mep_lint_decl(encoding(Enc), In, _) :- !, set_stream(In, encoding(Enc)).
mep_lint_decl((A, B), In, Home) :- !, mep_lint_decl(A, In, Home), mep_lint_decl(B, In, Home).
mep_lint_decl(_, _, _).
mep_lint_trusted(library(L), Home) :-
    absolute_file_name(library(L), F, [file_type(prolog), access(read), file_errors(fail)]),
    atom_concat(Home, _, F).
mep_lint_report(error(syntax_error(What), Ctx)) :- !,
    mep_lint_pos(Ctx, Line, Col),
    mep_lint_message(What, Msg),
    format("~d:~d:~s~n", [Line, Col, Msg]).
mep_lint_report(E) :- mep_lint_message(E, Msg), format("0:0:~s~n", [Msg]).
mep_lint_pos(stream(_, L, C, _), L, C) :- !.
mep_lint_pos(file(_, L, C, _), L, C) :- !.
mep_lint_pos(_, 0, 0).
mep_lint_message(T, S) :-
    (   catch(phrase('$messages':syntax_error(T), Lines), _, fail) -> true
    ;   Lines = ['~p'-[T]] ),
    with_output_to(codes(S0), print_message_lines(current_output, '', Lines)),
    exclude([C]>>(C == 0'\n), S0, S).
