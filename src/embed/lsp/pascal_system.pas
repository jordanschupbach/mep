unit System;
interface
type
  /// <summary>The root of every class.</summary>
  TObject = class
  public
    /// <summary>Creates an instance (TObject's constructor does nothing else).</summary>
    constructor Create;
    /// <summary>Destroys the instance; call <c>Free</c> rather than this.</summary>
    destructor Destroy; virtual;
    /// <summary>Destroys the instance when it is not <c>nil</c>.</summary>
    procedure Free;
    /// <summary>The name of the class.</summary>
    class function ClassName: ShortString;
    /// <summary>The class of the instance.</summary>
    function ClassType: TClass;
    /// <summary>Whether the class is <c>AClass</c> or derives from it.</summary>
    class function InheritsFrom(AClass: TClass): Boolean;
    /// <summary>A text form of the instance (the class name unless overridden).</summary>
    function ToString: AnsiString; virtual;
    /// <summary>Whether <c>Obj</c> equals the instance (identity unless overridden).</summary>
    function Equals(Obj: TObject): Boolean; virtual;
    /// <summary>A hash of the instance.</summary>
    function GetHashCode: PtrInt; virtual;
  end;
  /// <summary>The base class of exceptions (SysUtils).</summary>
  Exception = class(TObject)
  public
    /// <summary>An exception with the message <c>Msg</c>.</summary>
    constructor Create(const Msg: String);
    /// <summary>An exception with the message <c>Format(Msg, Args)</c>.</summary>
    constructor CreateFmt(const Msg: String; const Args: array of const);
    /// <summary>The exception's message.</summary>
    property Message: String;
  end;
/// <summary>Writes the arguments (any number, of simple types; <c>X:W:D</c> sets a width and decimals) and a line end to standard output, or to the text file given first.</summary>
procedure WriteLn(const Args: array of const);
/// <summary>Writes the arguments (any number, of simple types) to standard output, or to the text file given first.</summary>
procedure Write(const Args: array of const);
/// <summary>Reads values and then the rest of the line from standard input, or from the text file given first.</summary>
procedure ReadLn(var Args: array of const);
/// <summary>Reads values from standard input, or from the text file given first.</summary>
procedure Read(var Args: array of const);
/// <summary>The number of elements of an array, or of characters of a string.</summary>
function Length(const S: array of const): SizeInt;
/// <summary>Resizes a dynamic array or string to <c>NewLength</c> elements (multi-dimensional arrays take a length per dimension).</summary>
procedure SetLength(var A: array of const; NewLength: SizeInt);
/// <summary>The highest index of an array or string, or the largest value of an ordinal type.</summary>
function High(const X: array of const): SizeInt;
/// <summary>The lowest index of an array or string, or the smallest value of an ordinal type.</summary>
function Low(const X: array of const): SizeInt;
/// <summary>Increments an ordinal variable by <c>N</c> (1 by default).</summary>
procedure Inc(var X: Integer; N: Integer = 1);
/// <summary>Decrements an ordinal variable by <c>N</c> (1 by default).</summary>
procedure Dec(var X: Integer; N: Integer = 1);
/// <summary>The ordinal value of a character, enumeration value or other ordinal.</summary>
function Ord(X: Integer): Int64;
/// <summary>The character with ordinal value <c>X</c>.</summary>
function Chr(X: Byte): Char;
/// <summary>The successor of an ordinal value.</summary>
function Succ(X: Integer): Integer;
/// <summary>The predecessor of an ordinal value.</summary>
function Pred(X: Integer): Integer;
/// <summary><c>Count</c> characters (elements) of <c>S</c> starting at <c>Index</c> (1-based for strings, 0-based for dynamic arrays).</summary>
function Copy(const S: String; Index: SizeInt; Count: SizeInt): String;
/// <summary>The 1-based position of <c>Substr</c> in <c>S</c>, 0 when it does not occur.</summary>
function Pos(const Substr: String; const S: String): SizeInt;
/// <summary>Removes <c>Count</c> characters (elements) of <c>S</c> from <c>Index</c> on.</summary>
procedure Delete(var S: String; Index: SizeInt; Count: SizeInt);
/// <summary>Inserts <c>Source</c> into <c>S</c> at <c>Index</c>.</summary>
procedure Insert(const Source: String; var S: String; Index: SizeInt);
/// <summary>The strings (or dynamic arrays) joined.</summary>
function Concat(const S1: String; const S2: String): String;
/// <summary><c>X</c> rounded towards zero.</summary>
function Trunc(X: Double): Int64;
/// <summary><c>X</c> rounded to the nearest integer (halves to even).</summary>
function Round(X: Double): Int64;
/// <summary>The fractional part of <c>X</c>.</summary>
function Frac(X: Double): Double;
/// <summary>The integral part of <c>X</c>, as a real.</summary>
function Int(X: Double): Double;
/// <summary>The absolute value of <c>X</c>.</summary>
function Abs(X: Double): Double;
/// <summary><c>X * X</c>.</summary>
function Sqr(X: Double): Double;
/// <summary>The square root of <c>X</c>.</summary>
function Sqrt(X: Double): Double;
/// <summary>e raised to <c>X</c>.</summary>
function Exp(X: Double): Double;
/// <summary>The natural logarithm of <c>X</c>.</summary>
function Ln(X: Double): Double;
/// <summary>The sine of <c>X</c> (radians).</summary>
function Sin(X: Double): Double;
/// <summary>The cosine of <c>X</c> (radians).</summary>
function Cos(X: Double): Double;
/// <summary>The arctangent of <c>X</c> (radians).</summary>
function ArcTan(X: Double): Double;
/// <summary>A pseudo-random integer in 0 .. <c>Range</c> - 1; without an argument a real in [0, 1).</summary>
function Random(Range: Int64): Int64;
/// <summary>Seeds the random number generator from the clock.</summary>
procedure Randomize;
/// <summary>Whether a pointer, object or procedural variable is not <c>nil</c>.</summary>
function Assigned(const P: Pointer): Boolean;
/// <summary>Leaves the current routine, setting its result to <c>X</c> when given.</summary>
procedure Exit(const X: array of const);
/// <summary>Ends the program with exit code <c>ExitCode</c>.</summary>
procedure Halt(ExitCode: Integer = 0);
/// <summary>Allocates a variable for a typed pointer.</summary>
procedure New(var P: Pointer);
/// <summary>Frees a variable allocated with <c>New</c>.</summary>
procedure Dispose(var P: Pointer);
/// <summary>The size in bytes of a type or variable.</summary>
function SizeOf(const X: array of const): SizeInt;
/// <summary>Raises EAssertionFailed with <c>Msg</c> when <c>Condition</c> is false (with assertions on).</summary>
procedure Assert(Condition: Boolean; const Msg: String = '');
/// <summary>Adds <c>E</c> to the set <c>S</c>.</summary>
procedure Include(var S: array of const; E: Integer);
/// <summary>Removes <c>E</c> from the set <c>S</c>.</summary>
procedure Exclude(var S: array of const; E: Integer);
/// <summary>Converts the string <c>S</c> to a number in <c>V</c>; <c>Code</c> is 0 or the position of the first bad character.</summary>
procedure Val(const S: String; var V: Double; var Code: Integer);
/// <summary>The upper-case form of a character.</summary>
function UpCase(C: Char): Char;
/// <summary>The decimal text of <c>Value</c> (SysUtils).</summary>
function IntToStr(Value: Int64): String;
/// <summary>The integer written in <c>S</c>; raises EConvertError when it is not one (SysUtils).</summary>
function StrToInt(const S: String): Integer;
/// <summary>The integer written in <c>S</c>, or <c>Default</c> (SysUtils).</summary>
function StrToIntDef(const S: String; Default: Integer): Integer;
/// <summary>The text of <c>Value</c> (SysUtils).</summary>
function FloatToStr(Value: Double): String;
/// <summary>The real written in <c>S</c>; raises EConvertError when it is not one (SysUtils).</summary>
function StrToFloat(const S: String): Double;
/// <summary><c>Fmt</c> with its % specifiers (%d %s %f %.2f %x %g ...) replaced by <c>Args</c> (SysUtils).</summary>
function Format(const Fmt: String; const Args: array of const): String;
/// <summary><c>Value</c> formatted by the pattern <c>Fmt</c> ('0.00', '#,##0') (SysUtils).</summary>
function FormatFloat(const Fmt: String; Value: Double): String;
/// <summary><c>S</c> without leading and trailing blanks and control characters (SysUtils).</summary>
function Trim(const S: String): String;
/// <summary><c>S</c> in upper case (ASCII; SysUtils).</summary>
function UpperCase(const S: String): String;
/// <summary><c>S</c> in lower case (ASCII; SysUtils).</summary>
function LowerCase(const S: String): String;
/// <summary>Whether the strings are equal ignoring case (SysUtils).</summary>
function SameText(const S1: String; const S2: String): Boolean;
/// <summary><c>S</c> with <c>OldPattern</c> replaced by <c>NewPattern</c> (SysUtils).</summary>
function StringReplace(const S: String; const OldPattern: String; const NewPattern: String; Flags: TReplaceFlags): String;
/// <summary>Frees the object in <c>Obj</c> and sets the variable to <c>nil</c> (SysUtils).</summary>
procedure FreeAndNil(var Obj);
/// <summary>Whether the file exists (SysUtils).</summary>
function FileExists(const FileName: String): Boolean;
/// <summary>The greater of <c>A</c> and <c>B</c> (Math).</summary>
function Max(A: Double; B: Double): Double;
/// <summary>The smaller of <c>A</c> and <c>B</c> (Math).</summary>
function Min(A: Double; B: Double): Double;
/// <summary><c>Base</c> raised to <c>Exponent</c> (Math).</summary>
function Power(Base: Double; Exponent: Double): Double;
/// <summary>Whether <c>D</c> is NaN (Math).</summary>
function IsNan(D: Double): Boolean;
/// <summary>Whether <c>D</c> is infinite (Math).</summary>
function IsInfinite(D: Double): Boolean;
/// <summary>The largest integer not above <c>X</c> (Math).</summary>
function Floor(X: Double): Integer;
/// <summary>The smallest integer not below <c>X</c> (Math).</summary>
function Ceil(X: Double): Integer;
/// <summary>The base-10 logarithm of <c>X</c> (Math).</summary>
function Log10(X: Double): Double;
/// <summary>The sum of the values (Math).</summary>
function Sum(const Data: array of Double): Double;
/// <summary>The mean of the values (Math).</summary>
function Mean(const Data: array of Double): Double;
implementation
end.
