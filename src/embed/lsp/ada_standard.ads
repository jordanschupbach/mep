package Standard is
   type Boolean is (False, True);
   --  The type of conditions.
   type Integer is range -2 ** 31 .. 2 ** 31 - 1;
   --  The predefined integer type (32 bits with GNAT).
   subtype Natural is Integer range 0 .. Integer'Last;
   --  The non-negative integers.
   subtype Positive is Integer range 1 .. Integer'Last;
   --  The positive integers.
   type Short_Integer is range -2 ** 15 .. 2 ** 15 - 1;
   --  A 16-bit integer (GNAT).
   type Long_Integer is range -2 ** 63 .. 2 ** 63 - 1;
   --  A 64-bit integer (GNAT on 64-bit targets).
   type Long_Long_Integer is range -2 ** 63 .. 2 ** 63 - 1;
   --  The widest integer type (64 bits with GNAT).
   type Float is digits 6;
   --  The single-precision floating-point type.
   type Long_Float is digits 15;
   --  The double-precision floating-point type (C's double).
   type Long_Long_Float is digits 18;
   --  The widest floating-point type (80-bit extended with GNAT on x86).
   type Character is ('a');
   --  The 8-bit (Latin-1) characters.
   type Wide_Character is ('a');
   --  The 16-bit (BMP) characters.
   type Wide_Wide_Character is ('a');
   --  The 32-bit characters.
   type String is array (Positive range <>) of Character;
   --  An array of Character, indexed from its 'First (usually 1).
   type Wide_String is array (Positive range <>) of Wide_Character;
   --  An array of Wide_Character.
   type Wide_Wide_String is array (Positive range <>) of Wide_Wide_Character;
   --  An array of Wide_Wide_Character.
   type Duration is delta 0.000000001 range -((2 ** 63 - 1) * 0.000000001) .. +((2 ** 63 - 1) * 0.000000001);
   --  A time span in seconds (`delay 0.5;`).
   Constraint_Error : exception;
   --  A range, index, discriminant or null check failed, or arithmetic overflowed.
   Program_Error : exception;
   --  A program error (an elaboration check failed, a function ended without return).
   Storage_Error : exception;
   --  Storage ran out (a stack overflow, a failed allocator).
   Tasking_Error : exception;
   --  Communication with a task failed.
end Standard;
package ASCII is
   --  Names for the ASCII control characters (obsolescent: Ada.Characters.Latin_1 has them all).
   NUL : constant Character := Character'Val (0);
   --  The null character.
   HT : constant Character := Character'Val (9);
   --  Horizontal tab.
   LF : constant Character := Character'Val (10);
   --  Line feed (`Put_Line ("a" & ASCII.LF & "b")`).
   CR : constant Character := Character'Val (13);
   --  Carriage return.
   ESC : constant Character := Character'Val (27);
   --  Escape.
   Quotation : constant Character := '"';
   --  The double quote.
end ASCII;
package Ada is
   --  The root of the predefined library.
end Ada;
package Ada.Text_IO is
   --  Text input and output: standard input and output, and text files.

   type File_Type is limited private;
   --  A text file handle.
   type File_Mode is (In_File, Out_File, Append_File);
   --  How a file is opened.
   type Count is range 0 .. Natural'Last;
   --  A line, column or page count.
   subtype Positive_Count is Count range 1 .. Count'Last;
   --  A line, column or page number.
   procedure Put_Line (Item : String);
   --  Writes Item and a line terminator to standard output.
   procedure Put_Line (File : File_Type; Item : String);
   --  Writes Item and a line terminator to File.
   procedure Put (Item : String);
   --  Writes Item to standard output.
   procedure Put (Item : Character);
   --  Writes one character to standard output.
   procedure Put (File : File_Type; Item : String);
   --  Writes Item to File.
   procedure New_Line (Spacing : Positive_Count := 1);
   --  Writes Spacing line terminators to standard output.
   procedure New_Line (File : File_Type; Spacing : Positive_Count := 1);
   --  Writes Spacing line terminators to File.
   function Get_Line return String;
   --  The next line of standard input, without its terminator.
   function Get_Line (File : File_Type) return String;
   --  The next line of File, without its terminator.
   procedure Get_Line (Item : out String; Last : out Natural);
   --  Reads a line of standard input into Item; Last is the index of its last character.
   procedure Get (Item : out Character);
   --  Reads the next character of standard input.
   procedure Skip_Line (Spacing : Positive_Count := 1);
   --  Skips Spacing lines of standard input.
   function End_Of_File return Boolean;
   --  Whether standard input is at its end.
   function End_Of_File (File : File_Type) return Boolean;
   --  Whether File is at its end.
   procedure Open (File : in out File_Type; Mode : File_Mode; Name : String; Form : String := "");
   --  Opens the existing file Name.
   procedure Create (File : in out File_Type; Mode : File_Mode := Out_File; Name : String := ""; Form : String := "");
   --  Creates (or truncates) the file Name.
   procedure Close (File : in out File_Type);
   --  Closes File.
   function Is_Open (File : File_Type) return Boolean;
   --  Whether File is open.
   procedure Flush;
   --  Flushes standard output.
   function Standard_Output return File_Type;
   --  The standard output file.
   function Standard_Error return File_Type;
   --  The standard error file.
   function Standard_Input return File_Type;
   --  The standard input file.
   procedure Set_Output (File : File_Type);
   --  Makes File the current default output.
   End_Error : exception;
   --  A read past the end of a file.
   Name_Error : exception;
   --  Open or Create was given a file name that cannot be used.
   Use_Error : exception;
   --  An operation the file does not allow.
private
   type File_Type is null record;
end Ada.Text_IO;
package Ada.Integer_Text_IO is
   --  Text input and output of Integer values.
   procedure Put (Item : Integer; Width : Natural := 0; Base : Natural := 10);
   --  Writes Item, right-aligned in Width characters.
   procedure Get (Item : out Integer; Width : Natural := 0);
   --  Reads an integer from standard input.
end Ada.Integer_Text_IO;
package Ada.Float_Text_IO is
   --  Text input and output of Float values.
   procedure Put (Item : Float; Fore : Natural := 2; Aft : Natural := 5; Exp : Natural := 3);
   --  Writes Item with Fore digits before the point, Aft after it and an Exp-digit exponent (0: none).
   procedure Get (Item : out Float; Width : Natural := 0);
   --  Reads a number from standard input.
end Ada.Float_Text_IO;
package Ada.Long_Float_Text_IO is
   --  Text input and output of Long_Float values.
   procedure Put (Item : Long_Float; Fore : Natural := 2; Aft : Natural := 14; Exp : Natural := 3);
   --  Writes Item with Fore digits before the point, Aft after it and an Exp-digit exponent (0: none).
   procedure Get (Item : out Long_Float; Width : Natural := 0);
   --  Reads a number from standard input.
end Ada.Long_Float_Text_IO;
package Ada.Strings is
   --  Common declarations of the string packages.
   type Trim_End is (Left, Right, Both);
   --  Which end(s) Trim removes blanks from.
   type Direction is (Forward, Backward);
   --  The direction Index searches in.
end Ada.Strings;
package Ada.Strings.Fixed is
   --  Operations on fixed-length String values.
   function Trim (Source : String; Side : Trim_End) return String;
   --  Source without its leading (Left), trailing (Right) or both blanks.
   function Index (Source : String; Pattern : String; Going : Direction := Forward) return Natural;
   --  The index of the first occurrence of Pattern in Source, 0 when none.
   function Head (Source : String; Count : Natural; Pad : Character := ' ') return String;
   --  The first Count characters of Source, padded with Pad.
   function Tail (Source : String; Count : Natural; Pad : Character := ' ') return String;
   --  The last Count characters of Source, padded with Pad.
   function Count (Source : String; Pattern : String) return Natural;
   --  The number of occurrences of Pattern in Source.
end Ada.Strings.Fixed;
package Ada.Strings.Unbounded is
   --  Strings of any length, growing as needed.
   type Unbounded_String is private;
   --  A string of any length.
   Null_Unbounded_String : constant Unbounded_String;
   --  The empty string.
   function To_Unbounded_String (Source : String) return Unbounded_String;
   --  Source as an Unbounded_String.
   function To_String (Source : Unbounded_String) return String;
   --  Source as a String.
   function Length (Source : Unbounded_String) return Natural;
   --  The number of characters of Source.
   procedure Append (Source : in out Unbounded_String; New_Item : String);
   --  Appends New_Item to Source.
   function Element (Source : Unbounded_String; Index : Positive) return Character;
   --  The character at Index.
   function Slice (Source : Unbounded_String; Low : Positive; High : Natural) return String;
   --  The characters Low .. High of Source.
private
   type Unbounded_String is null record;
   Null_Unbounded_String : constant Unbounded_String := (null record);
end Ada.Strings.Unbounded;
package Ada.Characters is
end Ada.Characters;
package Ada.Characters.Handling is
   --  Classification and case conversion of characters.
   function Is_Letter (Item : Character) return Boolean;
   --  Whether Item is a letter.
   function Is_Digit (Item : Character) return Boolean;
   --  Whether Item is a decimal digit.
   function Is_Alphanumeric (Item : Character) return Boolean;
   --  Whether Item is a letter or a digit.
   function Is_Upper (Item : Character) return Boolean;
   --  Whether Item is an upper-case letter.
   function Is_Lower (Item : Character) return Boolean;
   --  Whether Item is a lower-case letter.
   function To_Upper (Item : String) return String;
   --  Item in upper case.
   function To_Lower (Item : String) return String;
   --  Item in lower case.
end Ada.Characters.Handling;
package Ada.Numerics is
   --  Mathematical constants.
   Pi : constant := 3.14159_26535_89793_23846_26433_83279_50288_41971_69399_37511;
   --  The ratio of a circle's circumference to its diameter.
   e : constant := 2.71828_18284_59045_23536_02874_71352_66249_77572_47093_69996;
   --  The base of the natural logarithm.
   Argument_Error : exception;
   --  An elementary function was given an argument outside its domain.
end Ada.Numerics;
package Ada.Numerics.Elementary_Functions is
   --  The elementary functions on Float (Long_Elementary_Functions: on Long_Float).
   function Sqrt (X : Float) return Float;
   --  The square root of X.
   function Log (X : Float) return Float;
   --  The natural logarithm of X.
   function Log (X, Base : Float) return Float;
   --  The logarithm of X to Base.
   function Exp (X : Float) return Float;
   --  e raised to X.
   function Sin (X : Float) return Float;
   --  The sine of X (radians).
   function Cos (X : Float) return Float;
   --  The cosine of X (radians).
   function Tan (X : Float) return Float;
   --  The tangent of X (radians).
   function Arctan (Y : Float; X : Float := 1.0) return Float;
   --  The angle (radians) whose tangent is Y / X.
end Ada.Numerics.Elementary_Functions;
package Ada.Numerics.Long_Elementary_Functions is
   --  The elementary functions on Long_Float.
   function Sqrt (X : Long_Float) return Long_Float;
   --  The square root of X.
   function Log (X : Long_Float) return Long_Float;
   --  The natural logarithm of X.
   function Exp (X : Long_Float) return Long_Float;
   --  e raised to X.
   function Sin (X : Long_Float) return Long_Float;
   --  The sine of X (radians).
   function Cos (X : Long_Float) return Long_Float;
   --  The cosine of X (radians).
end Ada.Numerics.Long_Elementary_Functions;
package Ada.Numerics.Float_Random is
   --  A pseudo-random Float generator.
   type Generator is limited private;
   --  A random number generator.
   procedure Reset (Gen : Generator);
   --  Seeds Gen from the clock.
   procedure Reset (Gen : Generator; Initiator : Integer);
   --  Seeds Gen with Initiator.
   function Random (Gen : Generator) return Float;
   --  A value in [0.0, 1.0].
private
   type Generator is null record;
end Ada.Numerics.Float_Random;
package Ada.Command_Line is
   --  The program's command line and exit status.
   function Argument_Count return Natural;
   --  The number of arguments.
   function Argument (Number : Positive) return String;
   --  Argument Number (1-based).
   function Command_Name return String;
   --  The name the program was invoked by.
   type Exit_Status is range 0 .. 255;
   --  A process exit status.
   Success : constant Exit_Status;
   --  Exit status 0.
   Failure : constant Exit_Status;
   --  Exit status 1.
   procedure Set_Exit_Status (Code : Exit_Status);
   --  The status the program exits with.
private
   Success : constant Exit_Status := 0;
   Failure : constant Exit_Status := 1;
end Ada.Command_Line;
package Ada.Exceptions is
   --  Information about exceptions and raising them with a message.
   type Exception_Id is private;
   --  Identifies an exception.
   type Exception_Occurrence is limited private;
   --  One raising of an exception (`when E : others =>`).
   function Exception_Message (X : Exception_Occurrence) return String;
   --  The message the exception was raised with.
   function Exception_Name (X : Exception_Occurrence) return String;
   --  The exception's full name.
   function Exception_Information (X : Exception_Occurrence) return String;
   --  The name, message and (with GNAT) traceback.
   procedure Raise_Exception (E : Exception_Id; Message : String := "");
   --  Raises E with Message.
   procedure Reraise_Occurrence (X : Exception_Occurrence);
   --  Raises X again.
private
   type Exception_Id is null record;
   type Exception_Occurrence is null record;
end Ada.Exceptions;
package Ada.Calendar is
   --  The time of day.
   type Time is private;
   --  A point in time.
   function Clock return Time;
   --  The current time.
private
   type Time is null record;
end Ada.Calendar;
package Ada.Finalization is
   --  Types with user-defined initialization, assignment and finalization.
   type Controlled is abstract tagged private;
   --  A type whose Initialize, Adjust and Finalize are called on creation, assignment and destruction.
   procedure Initialize (Object : in out Controlled);
   --  Called when an object is created without an initial value.
   procedure Adjust (Object : in out Controlled);
   --  Called after an assignment copies the object.
   procedure Finalize (Object : in out Controlled);
   --  Called when the object goes away.
   type Limited_Controlled is abstract tagged limited private;
   --  A limited type whose Initialize and Finalize are called on creation and destruction.
   procedure Initialize (Object : in out Limited_Controlled);
   --  Called when an object is created without an initial value.
   procedure Finalize (Object : in out Limited_Controlled);
   --  Called when the object goes away.
private
   type Controlled is abstract tagged null record;
   type Limited_Controlled is abstract tagged limited null record;
end Ada.Finalization;
package Ada.Containers is
   --  Common declarations of the container packages.
   type Count_Type is range 0 .. 2 ** 31 - 1;
   --  A number of elements.
   type Hash_Type is mod 2 ** 32;
   --  A hash value.
end Ada.Containers;
generic
   type Index_Type is range <>;
   type Element_Type is private;
package Ada.Containers.Vectors is
   --  Growable arrays (`package Int_Vectors is new Ada.Containers.Vectors (Positive, Integer);`).

   type Vector is tagged private;
   --  A growable array of Element_Type indexed by Index_Type (`V (I)`, `for E of V loop`).
   Empty_Vector : constant Vector;
   --  The vector with no elements.
   function Length (Container : Vector) return Count_Type;
   --  The number of elements.
   function Is_Empty (Container : Vector) return Boolean;
   --  Whether there are no elements.
   procedure Clear (Container : in out Vector);
   --  Removes every element.
   function Element (Container : Vector; Index : Index_Type) return Element_Type;
   --  The element at Index.
   procedure Replace_Element (Container : in out Vector; Index : Index_Type; New_Item : Element_Type);
   --  Sets the element at Index.
   procedure Append (Container : in out Vector; New_Item : Element_Type; Count : Count_Type := 1);
   --  Adds New_Item (Count times) at the end.
   procedure Prepend (Container : in out Vector; New_Item : Element_Type; Count : Count_Type := 1);
   --  Adds New_Item (Count times) at the start.
   procedure Insert (Container : in out Vector; Before : Index_Type; New_Item : Element_Type);
   --  Inserts New_Item before the element at Before.
   procedure Delete (Container : in out Vector; Index : Index_Type; Count : Count_Type := 1);
   --  Removes Count elements from Index on.
   procedure Delete_Last (Container : in out Vector; Count : Count_Type := 1);
   --  Removes the last Count elements.
   function First_Index (Container : Vector) return Index_Type;
   --  The index of the first element.
   function Last_Index (Container : Vector) return Index_Type;
   --  The index of the last element.
   function First_Element (Container : Vector) return Element_Type;
   --  The first element.
   function Last_Element (Container : Vector) return Element_Type;
   --  The last element.
   function Find_Index (Container : Vector; Item : Element_Type; Index : Index_Type := Index_Type'First) return Index_Type;
   --  The index of the first element equal to Item from Index on (No_Index when none).
   function Contains (Container : Vector; Item : Element_Type) return Boolean;
   --  Whether some element equals Item.
   procedure Reserve_Capacity (Container : in out Vector; Capacity : Count_Type);
   --  Makes room for Capacity elements.
   procedure Reverse_Elements (Container : in out Vector);
   --  Reverses the order of the elements.
private
   type Vector is tagged null record;
   Empty_Vector : constant Vector := (null record);
end Ada.Containers.Vectors;
generic
   type Index_Type is range <>;
   type Element_Type (<>) is private;
package Ada.Containers.Indefinite_Vectors is
   --  Growable arrays of an indefinite type (String).

   type Vector is tagged private;
   --  A growable array of Element_Type indexed by Index_Type (`V (I)`, `for E of V loop`).
   function Length (Container : Vector) return Count_Type;
   --  The number of elements.
   function Is_Empty (Container : Vector) return Boolean;
   --  Whether there are no elements.
   procedure Clear (Container : in out Vector);
   --  Removes every element.
   function Element (Container : Vector; Index : Index_Type) return Element_Type;
   --  The element at Index.
   procedure Append (Container : in out Vector; New_Item : Element_Type; Count : Count_Type := 1);
   --  Adds New_Item (Count times) at the end.
   function First_Index (Container : Vector) return Index_Type;
   --  The index of the first element.
   function Last_Index (Container : Vector) return Index_Type;
   --  The index of the last element.
   function Contains (Container : Vector; Item : Element_Type) return Boolean;
   --  Whether some element equals Item.
private
   type Vector is tagged null record;
end Ada.Containers.Indefinite_Vectors;
generic
   type Object (<>) is limited private;
   type Name is access Object;
procedure Ada.Unchecked_Deallocation (X : in out Name);
--  Frees the object X designates and sets X to null (instantiate it per access type).
package Interfaces is
   --  The machine's integer types.
   type Integer_8 is range -2 ** 7 .. 2 ** 7 - 1;
   type Integer_16 is range -2 ** 15 .. 2 ** 15 - 1;
   type Integer_32 is range -2 ** 31 .. 2 ** 31 - 1;
   type Integer_64 is range -2 ** 63 .. 2 ** 63 - 1;
   type Unsigned_8 is mod 2 ** 8;
   type Unsigned_16 is mod 2 ** 16;
   type Unsigned_32 is mod 2 ** 32;
   type Unsigned_64 is mod 2 ** 64;
end Interfaces;
