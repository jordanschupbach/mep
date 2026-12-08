(** Option values. *)

type 'a t = 'a option = None | Some of 'a

val none : 'a option
val some : 'a -> 'a option
val value : 'a option -> default:'a -> 'a
(** [value o ~default] is [v] if [o] is [Some v] and [default] otherwise. *)

val get : 'a option -> 'a
val bind : 'a option -> ('a -> 'b option) -> 'b option
val map : ('a -> 'b) -> 'a option -> 'b option
val fold : none:'a -> some:('b -> 'a) -> 'b option -> 'a
val iter : ('a -> unit) -> 'a option -> unit
val is_none : 'a option -> bool
val is_some : 'a option -> bool
val to_list : 'a option -> 'a list
