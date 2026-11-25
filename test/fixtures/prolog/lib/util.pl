:- module(util, [square/2, greeting//1]).

%!  square(+X:number, -Y:number) is det.
%
%   Y is X squared.
square(X, Y) :- Y is X * X.

%!  greeting(?Name)// is det.
%
%   A greeting for Name.
greeting(Name) --> "hello, ", name(Name).

name(Name) --> [C], { atom_codes(Name, [C]) }.
