(** Strings. *)

type t = string

val make : int -> char -> string
val init : int -> (int -> char) -> string
val length : string -> int
(** [length s] is the length (number of bytes/characters) of [s]. *)

val get : string -> int -> char
val sub : string -> int -> int -> string
(** [sub s pos len] is a string of length [len], containing the
    substring of [s] that starts at position [pos] and has length [len]. *)

val concat : string -> string list -> string
(** [concat sep ss] concatenates the list of strings [ss], inserting
    the separator string [sep] between each. *)

val equal : t -> t -> bool
val compare : t -> t -> int
val starts_with : prefix:string -> string -> bool
val ends_with : suffix:string -> string -> bool
val contains : string -> char -> bool
val index_opt : string -> char -> int option
val split_on_char : char -> string -> string list
(** [split_on_char sep s] is the list of all (possibly empty)
    substrings of [s] that are delimited by the character [sep]. *)

val map : (char -> char) -> string -> string
val iter : (char -> unit) -> string -> unit
val trim : string -> string
(** [trim s] is [s] without leading and trailing whitespace. *)

val uppercase_ascii : string -> string
val lowercase_ascii : string -> string
val capitalize_ascii : string -> string
