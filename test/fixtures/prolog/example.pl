% CMD: just TARGET=example run-prolog
% A program using the binding and a local library.
:- use_module(library(datamunge)).
:- use_module(library(lists)).
:- use_module(lib/util).
:- initialization(main, main).

:- dynamic seen/1.

%!  report(+Label, +Value) is det.
%
%   Prints Label and Value.
report(Label, Value) :-
    format("~w: ~w~n", [Label, Value]).

double(X, Y) :- Y is 2 * X.

total([], 0).
total([X|Xs], T) :-
    total(Xs, T0),
    T is T0 + X.

digits([D|T]) --> digit(D), digits(T).
digits([D]) --> digit(D).
digit(D) --> [D], { code_type(D, digit) }.

main :-
    data_frame_new(Cars),
    data_frame_add_numeric_column(Cars, "hp", [110.0, 93.0, 175.0]),
    data_frame_nrows(Cars, Rows),
    report(rows, Rows),
    lm_new(Cars, "hp ~ 1", Model),
    lm_print_summary(Model),
    maplist(double, [1, 2, 3], Doubled),
    total(Doubled, Sum),
    report(sum, Sum),
    square(3, Nine),
    report(nine, Nine),
    phrase(digits(Ds), `123`),
    atom_codes(A, Ds),
    report(digits, A),
    forall(member(X, [a, b]), assertz(seen(X))),
    sum_list([1, 2], S2),
    report(sum_list, S2).
