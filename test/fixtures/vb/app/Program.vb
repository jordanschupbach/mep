Imports Datamunge

Module Program
    ''' <summary>Prints the iris frame's largest sepal length.</summary>
    ''' <param name="args">Ignored.</param>
    Sub Main(args As String())
        Dim df = Data.Iris()
        Dim sorted = df.SortBy("sepal_length", descending:=True)
        Dim fresh = New DataFrame(3)
        Dim typed As DataFrame = sorted
        Dim made As New DataFrame(2)
        Console.WriteLine("rows " & sorted.RowCount & " first " & sorted.Head("sepal_length", 1)(0))
        Console.WriteLine(fresh.RowCount + typed.RowCount + made.RowCount)
    End Sub
End Module
