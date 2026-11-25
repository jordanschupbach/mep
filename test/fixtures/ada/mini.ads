--  A datamunge-shaped binding: a tagged handle type with primitive operations.
with Ada.Containers.Vectors;

package Mini is
   --  Tiny data frames for mep's Ada language server tests.

   package Long_Float_Vectors is new Ada.Containers.Vectors (Positive, Long_Float);
   subtype Long_Float_Vector is Long_Float_Vectors.Vector;
   --  A sequence of Long_Float.

   type Frame_Record is tagged private;
   --  A table of named numeric columns.

   type Frame is access all Frame_Record'Class;
   --  A handle to a frame.

   type Color is (Red, Green, Blue);
   --  A colour.

   type Point is record
      X : Long_Float := 0.0;
      --  The horizontal position.
      Y : Long_Float := 0.0;
      --  The vertical position.
   end record;
   --  A point in the plane.

   Missing_Column : exception;
   --  A column name that the frame does not have.

   Max_Columns : constant := 64;
   --  The most columns a frame holds.

   function New_Frame return Frame;
   --  A new empty frame.
   --
   --  @return The frame (free it with Free).

   function Nrows (Self : Frame_Record) return Natural;
   --  The number of rows.

   procedure Add_Column (Self : in out Frame_Record; Name : String; Values : Long_Float_Vector);
   --  Adds a numeric column.
   --
   --  @param Name The column's name.
   --  @param Values Its values.
   --  @exception Missing_Column Never, in fact.

   function Column (Self : Frame_Record; Name : String) return Long_Float_Vector;
   --  The values of column Name.
   --
   --  Example:
   --
   --       V : Long_Float_Vector := F.Column ("x");

   function Column (Self : Frame_Record; Index : Positive) return Long_Float_Vector;
   --  The values of the column at Index.

   procedure Free (Self : in out Frame);
   --  Releases the frame.

   package Data is
      --  Bundled data sets.

      function Iris return Frame;
      --  Edgar Anderson's iris measurements, 150 x 5.
   end Data;

private
   type Frame_Record is tagged record
      Rows : Natural := 0;
   end record;
end Mini;
