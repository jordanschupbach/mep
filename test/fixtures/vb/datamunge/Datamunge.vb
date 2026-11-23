' A stand-in for datamunge's generated Visual Basic binding: the same shape
' (a namespace, classes, a module of functions, XML doc comments), pure VB.
Option Strict On

Imports System
Imports System.Collections.Generic

Namespace Datamunge

    ''' <summary>
    ''' A table of named columns of numbers.
    ''' </summary>
    ''' <remarks>Rows are numbered from 0. <see cref="DataFrame.SortBy"/> returns a new frame.</remarks>
    Public Class DataFrame
        Private ReadOnly columns As New Dictionary(Of String, List(Of Double))()
        Private ReadOnly order As New List(Of String)()

        ''' <summary>Makes a frame of <paramref name="rows"/> rows and no columns.</summary>
        ''' <param name="rows">How many rows.</param>
        Public Sub New(rows As Integer)
            Me.RowCount = rows
        End Sub

        ''' <summary>The number of rows.</summary>
        Public ReadOnly Property RowCount As Integer

        ''' <summary>The column names, in order.</summary>
        Public ReadOnly Property Names As IReadOnlyList(Of String)
            Get
                Return order
            End Get
        End Property

        ''' <summary>Adds (or replaces) a column.</summary>
        ''' <param name="name">The column's name.</param>
        ''' <param name="values">One value per row.</param>
        ''' <returns>This frame, for chaining.</returns>
        Public Function AddColumn(name As String, values As IEnumerable(Of Double)) As DataFrame
            If Not columns.ContainsKey(name) Then order.Add(name)
            columns(name) = New List(Of Double)(values)
            Return Me
        End Function

        ''' <summary>Sorts the rows by one column.</summary>
        ''' <param name="column">The column's name.</param>
        ''' <param name="descending">Largest first.</param>
        ''' <returns>A new, sorted frame.</returns>
        ''' <exception cref="System.ArgumentException">When there is no such column.</exception>
        ''' <example>
        ''' <code>
        ''' Dim sorted = df.SortBy("sepal_length", descending:=True)
        ''' </code>
        ''' </example>
        Public Function SortBy(column As String, Optional descending As Boolean = False) As DataFrame
            If Not columns.ContainsKey(column) Then Throw New ArgumentException("no column " & column)
            Dim keys = columns(column)
            Dim index As New List(Of Integer)()
            For i = 0 To RowCount - 1
                index.Add(i)
            Next
            index.Sort(Function(a, b) If(descending, keys(b).CompareTo(keys(a)), keys(a).CompareTo(keys(b))))
            Dim result As New DataFrame(RowCount)
            For Each name In order
                Dim source = columns(name)
                Dim sorted As New List(Of Double)()
                For Each i In index
                    sorted.Add(source(i))
                Next
                result.AddColumn(name, sorted)
            Next
            Return result
        End Function

        ''' <summary>The first <paramref name="n"/> values of a column.</summary>
        ''' <param name="column">The column's name.</param>
        ''' <param name="n">How many values.</param>
        Public Function Head(column As String, n As Integer) As Double()
            Dim values = columns(column)
            Dim count = Math.Min(n, values.Count)
            Dim out(count - 1) As Double
            For i = 0 To count - 1
                out(i) = values(i)
            Next
            Return out
        End Function
    End Class

    ''' <summary>Example data sets.</summary>
    Public Module Data
        ''' <summary>A few rows of Fisher's iris data.</summary>
        ''' <returns>A frame with the columns <c>sepal_length</c> and <c>petal_length</c>.</returns>
        Public Function Iris() As DataFrame
            Dim df As New DataFrame(4)
            df.AddColumn("sepal_length", {5.1, 4.9, 7.0, 6.3})
            df.AddColumn("petal_length", {1.4, 1.4, 4.7, 6.0})
            Return df
        End Function
    End Module

End Namespace
