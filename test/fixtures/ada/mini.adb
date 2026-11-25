package body Mini is

   function New_Frame return Frame is
   begin
      return new Frame_Record;
   end New_Frame;

   function Nrows (Self : Frame_Record) return Natural is
   begin
      return Self.Rows;
   end Nrows;

   procedure Add_Column (Self : in out Frame_Record; Name : String; Values : Long_Float_Vector) is
      Count : constant Natural := Natural (Values.Length);
   begin
      if Name'Length > 0 then
         Self.Rows := Count;
      end if;
   end Add_Column;

   function Column (Self : Frame_Record; Name : String) return Long_Float_Vector is
      pragma Unreferenced (Self, Name);
      Result : Long_Float_Vector;
   begin
      return Result;
   end Column;

   function Column (Self : Frame_Record; Index : Positive) return Long_Float_Vector is
      pragma Unreferenced (Self, Index);
   begin
      return Long_Float_Vectors.Empty_Vector;
   end Column;

   procedure Free (Self : in out Frame) is
   begin
      Self := null;
   end Free;

   package body Data is
      function Iris return Frame is
      begin
         return New_Frame;
      end Iris;
   end Data;

end Mini;
