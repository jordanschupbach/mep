// CMD: echo fixture
program example;

{$mode objfpc}{$H+}

uses
  SysUtils, datamunge;

/// <summary>Prints the frame's size.</summary>
/// <param name="AFrame">The frame.</param>
procedure Show(AFrame: TDataFrame; const ATitle: String);
var
  N: Integer;
begin
  N := AFrame.RowCount;
  WriteLn(ATitle, ': ', N);
end;

var
  Sales, Picked: TDataFrame;
  Frames: TArrayOfDataFrame;
  Total: Double;
begin
  Sales := TDataFrame.Create('sales.csv');
  try
    Picked := Sales.Select(['region', 'sales']);
    Show(Picked, 'picked');
    Total := Sales.Column('sales').Count;
    Frames := nil;
    SetLength(Frames, 1);
    Frames[0] := Picked;
    WriteLn(Frames[0].RowCount);
    WriteLn(Sales['sales'].Count, Total:0:2);
  finally
    sales.Free;
  end;
end.
