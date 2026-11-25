--  Uses Mini the way datamunge's examples use their binding.
with Ada.Text_IO; use Ada.Text_IO;
with Mini; use Mini;

procedure Example is
   F : Frame := New_Frame;
   P : Point;
   Total : Long_Float := 0.0;
begin
   F.Add_Column ("x", Long_Float_Vectors.Empty_Vector);
   for V of F.Column ("x") loop
      Total := Total + V;
   end loop;
   P.X := Total;
   Put_Line ("rows" & Natural'Image (F.Nrows) & Long_Float'Image (P.X));
   declare
      Iris : constant Frame := Data.Iris;
   begin
      Put_Line (Iris.Nrows'Image);
   end;
   Free (F);
end Example;
