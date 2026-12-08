(** List operations.

    Some functions are flagged as not tail-recursive. *)

type 'a t = 'a list = [] | (::) of 'a * 'a list

val length : 'a list -> int
(** Return the length (number of elements) of the given list. *)

val hd : 'a list -> 'a
(** Return the first element of the given list.
    @raise Failure if the list is empty. *)

val tl : 'a list -> 'a list
(** Return the given list without its first element.
    @raise Failure if the list is empty. *)

val nth : 'a list -> int -> 'a
(** Return the [n]-th element of the given list.
    @raise Failure if the list is too short. *)

val rev : 'a list -> 'a list
(** List reversal. *)

val append : 'a list -> 'a list -> 'a list
(** [append l0 l1] appends [l1] to [l0]. Same function as the infix operator [@]. *)

val concat : 'a list list -> 'a list
(** Concatenate a list of lists. *)

val iter : ('a -> unit) -> 'a list -> unit
(** [iter f [a1; ...; an]] applies function [f] in turn to [[a1; ...; an]]. *)

val iteri : (int -> 'a -> unit) -> 'a list -> unit

val map : ('a -> 'b) -> 'a list -> 'b list
(** [map f [a1; ...; an]] applies function [f] to [a1, ..., an],
    and builds the list [[f a1; ...; f an]] with the results returned by [f]. *)

val mapi : (int -> 'a -> 'b) -> 'a list -> 'b list
val filter_map : ('a -> 'b option) -> 'a list -> 'b list
val concat_map : ('a -> 'b list) -> 'a list -> 'b list

val fold_left : ('acc -> 'a -> 'acc) -> 'acc -> 'a list -> 'acc
(** [fold_left f init [b1; ...; bn]] is [f (... (f (f init b1) b2) ...) bn]. *)

val fold_right : ('a -> 'acc -> 'acc) -> 'a list -> 'acc -> 'acc
(** [fold_right f [a1; ...; an] init] is [f a1 (f a2 (... (f an init) ...))].
    Not tail-recursive. *)

val for_all : ('a -> bool) -> 'a list -> bool
val exists : ('a -> bool) -> 'a list -> bool
val mem : 'a -> 'a list -> bool

val find : ('a -> bool) -> 'a list -> 'a
(** [find f l] returns the first element of the list [l] that satisfies the predicate [f].
    @raise Not_found if there is no value that satisfies [f] in the list [l]. *)

val find_opt : ('a -> bool) -> 'a list -> 'a option

val filter : ('a -> bool) -> 'a list -> 'a list
(** [filter f l] returns all the elements of the list [l] that satisfy the predicate [f]. *)

val partition : ('a -> bool) -> 'a list -> 'a list * 'a list
val assoc : 'a -> ('a * 'b) list -> 'b
val assoc_opt : 'a -> ('a * 'b) list -> 'b option
val combine : 'a list -> 'b list -> ('a * 'b) list
val split : ('a * 'b) list -> 'a list * 'b list

val sort : ('a -> 'a -> int) -> 'a list -> 'a list
(** Sort a list in increasing order according to a comparison function. *)

val init : int -> (int -> 'a) -> 'a list
val to_seq : 'a list -> 'a Seq.t
val of_seq : 'a Seq.t -> 'a list
