/// <summary>A datamunge-shaped binding: classes over TNativeObject with XML doc comments.</summary>
unit datamunge;

{$mode objfpc}{$H+}

interface

uses
  SysUtils;

type
  TArrayOfString = array of String;
  TArrayOfDouble = array of Double;

  /// <summary>How rows are ordered.</summary>
  TOrder = (oAscending, oDescending);

  /// <summary>An owned native handle.</summary>
  TNativeObject = class
  protected
    FHandle: Pointer;
  public
    /// <summary>Whether the handle is live.</summary>
    function IsValid: Boolean;
    /// <summary>The raw handle.</summary>
    property Handle: Pointer read FHandle;
  end;

  TDataFrame = class;

  /// <summary>A column of a <see cref="TDataFrame"/>.</summary>
  TSeries = class(TNativeObject)
  public
    /// <summary>The number of values.</summary>
    function Count: Integer;
    /// <summary>The values as doubles.</summary>
    function Values: TArrayOfDouble;
  end;

  /// <summary>SWIG-friendly facade for the C++ dataframe API exposed to bindings.</summary>
  /// <remarks>
  /// <para>Wraps the C++ class <c>datamunge::DataFrame</c>.</para>
  /// </remarks>
  TDataFrame = class(TNativeObject)
  public
    /// <summary>Calls the C++ constructor of <c>datamunge::DataFrame</c>.</summary>
    constructor Create; overload;
    /// <summary>A frame read from a CSV file.</summary>
    /// <param name="APath">The file.</param>
    constructor Create(const APath: String); overload;
    /// <summary>Calls the C++ method <c>datamunge::DataFrame::select</c>.</summary>
    /// <param name="ASelectedColumns">A <c>TArrayOfString</c>.</param>
    function Select(const ASelectedColumns: TArrayOfString): TDataFrame; overload;
    /// <summary>Rows sorted by a column.</summary>
    /// <param name="AColumn">The column.</param>
    /// <param name="AAscending">Ascending when true.</param>
    /// <returns>A new frame.</returns>
    function SortBy(const AColumn: String; AAscending: Boolean = True): TDataFrame;
    /// <summary>The column named <c>AName</c>.</summary>
    function Column(const AName: String): TSeries;
    /// <summary>The number of rows.</summary>
    function RowCount: Integer;
    /// <summary>The columns by name.</summary>
    property Columns[const AName: String]: TSeries read Column; default;
  end;

  TArrayOfDataFrame = array of TDataFrame;

/// <summary>The iris data set.</summary>
function Iris: TDataFrame;

implementation

function TNativeObject.IsValid: Boolean;
begin
  Result := FHandle <> nil;
end;

function TSeries.Count: Integer;
begin
  Result := 0;
end;

function TSeries.Values: TArrayOfDouble;
begin
  Result := nil;
end;

constructor TDataFrame.Create;
begin
  inherited Create;
end;

constructor TDataFrame.Create(const APath: String);
begin
  inherited Create;
end;

function TDataFrame.Select(const ASelectedColumns: TArrayOfString): TDataFrame;
begin
  Result := TDataFrame.Create;
end;

function TDataFrame.SortBy(const AColumn: String; AAscending: Boolean): TDataFrame;
begin
  Result := Self;
end;

function TDataFrame.Column(const AName: String): TSeries;
begin
  Result := nil;
end;

function TDataFrame.RowCount: Integer;
begin
  Result := 0;
end;

function Iris: TDataFrame;
begin
  Result := TDataFrame.Create;
end;

end.
