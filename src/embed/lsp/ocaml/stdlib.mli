(** The OCaml Standard library.

    This module is automatically opened at the beginning of each
    compilation. All components of this module can therefore be referred
    by their short name, without prefixing them by [Stdlib]. *)

(** {1 Exceptions} *)

external raise : exn -> 'a = "%raise"
(** Raise the given exception value *)

val invalid_arg : string -> 'a
(** Raise exception [Invalid_argument] with the given string. *)

val failwith : string -> 'a
(** Raise exception [Failure] with the given string. *)

exception Exit
(** The [Exit] exception is not raised by any library function.  It is
    provided for use in your programs. *)

exception Not_found
exception Invalid_argument of string
exception Failure of string
exception Division_by_zero
exception End_of_file

(** {1 Comparisons} *)

external ( = ) : 'a -> 'a -> bool = "%equal"
(** [e1 = e2] tests for structural equality of [e1] and [e2]. *)

external ( <> ) : 'a -> 'a -> bool = "%notequal"
(** Negation of {!Stdlib.( = )}. *)

external ( < ) : 'a -> 'a -> bool = "%lessthan"
external ( > ) : 'a -> 'a -> bool = "%greaterthan"
external ( <= ) : 'a -> 'a -> bool = "%lessequal"
external ( >= ) : 'a -> 'a -> bool = "%greaterequal"

external compare : 'a -> 'a -> int = "%compare"
(** [compare x y] returns [0] if [x] is equal to [y], a negative integer if
    [x] is less than [y], and a positive integer if [x] is greater than [y]. *)

val min : 'a -> 'a -> 'a
(** Return the smaller of the two arguments. *)

val max : 'a -> 'a -> 'a
(** Return the greater of the two arguments. *)

external ( == ) : 'a -> 'a -> bool = "%eq"
(** [e1 == e2] tests for physical equality of [e1] and [e2]. *)

external ( != ) : 'a -> 'a -> bool = "%noteq"

(** {1 Boolean operations} *)

external not : bool -> bool = "%boolnot"
(** The boolean negation. *)

external ( && ) : bool -> bool -> bool = "%sequand"
external ( || ) : bool -> bool -> bool = "%sequor"

(** {1 Composition operators} *)

external ( |> ) : 'a -> ('a -> 'b) -> 'b = "%revapply"
(** Reverse-application operator: [x |> f |> g] is exactly equivalent
    to [g (f (x))]. *)

external ( @@ ) : ('a -> 'b) -> 'a -> 'b = "%apply"
(** Application operator: [g @@ f @@ x] is exactly equivalent to [g (f (x))]. *)

(** {1 Integer arithmetic} *)

external ( ~- ) : int -> int = "%negint"
external ( + ) : int -> int -> int = "%addint"
external ( - ) : int -> int -> int = "%subint"
external ( * ) : int -> int -> int = "%mulint"
external ( / ) : int -> int -> int = "%divint"
external ( mod ) : int -> int -> int = "%modint"

val abs : int -> int
(** [abs x] is the absolute value of [x]. *)

val max_int : int
val min_int : int

external succ : int -> int = "%succint"
(** [succ x] is [x + 1]. *)

external pred : int -> int = "%predint"
(** [pred x] is [x - 1]. *)

(** {1 Floating-point arithmetic} *)

external ( +. ) : float -> float -> float = "%addfloat"
external ( -. ) : float -> float -> float = "%subfloat"
external ( *. ) : float -> float -> float = "%mulfloat"
external ( /. ) : float -> float -> float = "%divfloat"
external ( ** ) : float -> float -> float = "caml_power_float"
external sqrt : float -> float = "caml_sqrt_float"
(** Square root. *)

external exp : float -> float = "caml_exp_float"
external log : float -> float = "caml_log_float"
external sin : float -> float = "caml_sin_float"
external cos : float -> float = "caml_cos_float"
external floor : float -> float = "caml_floor_float"
external ceil : float -> float = "caml_ceil_float"
external abs_float : float -> float = "%absfloat"
external float_of_int : int -> float = "%floatofint"
(** Convert an integer to floating-point. *)

external float : int -> float = "%floatofint"
(** Same as {!float_of_int}. *)

external truncate : float -> int = "%intoffloat"
external int_of_float : float -> int = "%intoffloat"
(** Truncate the given floating-point number to an integer. *)

val infinity : float
val nan : float

(** {1 String operations} *)

val ( ^ ) : string -> string -> string
(** String concatenation. *)

(** {1 Character operations} *)

external int_of_char : char -> int = "%identity"
(** Return the ASCII code of the argument. *)

val char_of_int : int -> char
(** Return the character with the given ASCII code.
    @raise Invalid_argument if the argument is outside the range 0--255. *)

(** {1 Unit operations} *)

external ignore : 'a -> unit = "%ignore"
(** Discard the value of its argument and return [()]. *)

(** {1 String conversion functions} *)

val string_of_bool : bool -> string
val bool_of_string : string -> bool
val string_of_int : int -> string
(** Return the string representation of an integer, in decimal. *)

external int_of_string : string -> int = "caml_int_of_string"
(** Convert the given string to an integer.
    @raise Failure if the given string is not a valid representation of an integer. *)

val int_of_string_opt : string -> int option
val string_of_float : float -> string
external float_of_string : string -> float = "caml_float_of_string"
val float_of_string_opt : string -> float option

(** {1 Pair operations} *)

external fst : 'a * 'b -> 'a = "%field0"
(** Return the first component of a pair. *)

external snd : 'a * 'b -> 'b = "%field1"
(** Return the second component of a pair. *)

(** {1 List operations} *)

val ( @ ) : 'a list -> 'a list -> 'a list
(** [l0 @ l1] appends [l1] to [l0]. *)

(** {1 Output functions on standard output} *)

val print_char : char -> unit
val print_string : string -> unit
(** Print a string on standard output. *)

val print_int : int -> unit
val print_float : float -> unit
val print_endline : string -> unit
(** Print a string, followed by a newline character, on
    standard output and flush standard output. *)

val print_newline : unit -> unit

(** {1 Output functions on standard error} *)

val prerr_string : string -> unit
val prerr_endline : string -> unit
(** Print a string, followed by a newline character on standard
    error and flush standard error. *)

(** {1 Input functions on standard input} *)

val read_line : unit -> string
(** Flush standard output, then read characters from standard input
    until a newline character is encountered. *)

val read_int : unit -> int

(** {1 References} *)

type 'a ref = { mutable contents : 'a }
(** The type of references (mutable indirection cells) containing
    a value of type ['a]. *)

external ref : 'a -> 'a ref = "%makemutable"
(** Return a fresh reference containing the given value. *)

external ( ! ) : 'a ref -> 'a = "%field0"
(** [!r] returns the current contents of reference [r]. *)

external ( := ) : 'a ref -> 'a -> unit = "%setfield0"
(** [r := a] stores the value of [a] in reference [r]. *)

external incr : int ref -> unit = "%incr"
(** Increment the integer contained in the given reference. *)

external decr : int ref -> unit = "%decr"

(** {1 Result type} *)

type ('a, 'b) result = Ok of 'a | Error of 'b

(** {1 Program termination} *)

val exit : int -> 'a
(** Terminate the process, returning the given status code to the
    operating system. *)

val at_exit : (unit -> unit) -> unit

module Array = Stdlib__Array
module Buffer = Stdlib__Buffer
module Char = Stdlib__Char
module Filename = Stdlib__Filename
module Format = Stdlib__Format
module Fun = Stdlib__Fun
module Hashtbl = Stdlib__Hashtbl
module Int = Stdlib__Int
module List = Stdlib__List
module Map = Stdlib__Map
module Option = Stdlib__Option
module Printf = Stdlib__Printf
module Result = Stdlib__Result
module Seq = Stdlib__Seq
module Set = Stdlib__Set
module String = Stdlib__String
module Sys = Stdlib__Sys
