' A tour of VB.NET syntax, used to check mep's grammar, formatter and server.
Option Strict On
Option Explicit On
Option Infer On

Imports System
Imports System.Collections.Generic
Imports System.Linq
Imports System.Text
Imports Sys = System
Imports System.Threading.Tasks

<Assembly: CLSCompliant(True)>

Namespace Kitchen.Sink

    ''' <summary>A shape with an area.</summary>
    Public Interface IShape
        ''' <summary>The area.</summary>
        Function Area() As Double
        ReadOnly Property Name As String
        Sub Describe(sb As StringBuilder)
        Event Changed As EventHandler
    End Interface

    Public Delegate Function Transform(Of T)(value As T) As T

    <Flags>
    Public Enum Colors As Integer
        None = 0
        Red = 1
        Green = 2
        Blue = Red Or Green
    End Enum

    ''' <summary>
    ''' Base of all shapes.
    ''' </summary>
    ''' <remarks>Abstract.</remarks>
    Public MustInherit Class Shape
        Implements IShape

        Private Shared count As Integer = 0
        Protected ReadOnly id As Integer
        Public Event Changed As EventHandler Implements IShape.Changed

        Protected Sub New()
            count += 1
            id = count
        End Sub

        Public MustOverride Function Area() As Double Implements IShape.Area

        Public Overridable ReadOnly Property Name As String Implements IShape.Name
            Get
                Return [GetType]().Name
            End Get
        End Property

        Public Sub Describe(sb As StringBuilder) Implements IShape.Describe
            sb.Append(Name).Append(": ").Append(Area().ToString("F2"))
        End Sub

        Protected Sub OnChanged()
            RaiseEvent Changed(Me, EventArgs.Empty)
        End Sub
    End Class

    Public NotInheritable Class Circle
        Inherits Shape

        Private _radius As Double

        ''' <summary>Makes a circle.</summary>
        ''' <param name="radius">The radius.</param>
        Public Sub New(radius As Double)
            MyBase.New()
            _radius = radius
        End Sub

        Public Property Radius As Double
            Get
                Return _radius
            End Get
            Set(value As Double)
                If value < 0 Then Throw New ArgumentOutOfRangeException(NameOf(value))
                _radius = value
                OnChanged()
            End Set
        End Property

        Public Property Tag As String = "circle"
        Public Property Weights As New List(Of Double)

        Public Overrides Function Area() As Double
            Return Math.PI * _radius ^ 2
        End Function

        Public Shared Operator +(a As Circle, b As Circle) As Circle
            Return New Circle(a.Radius + b.Radius)
        End Operator

        Public Shared Widening Operator CType(c As Circle) As Double
            Return c.Radius
        End Operator
    End Class

    Public Structure Point
        Public X As Integer, Y As Integer

        Public Sub New(x As Integer, y As Integer)
            Me.X = x : Me.Y = y
        End Sub

        Public Overrides Function ToString() As String
            Return $"({X}, {Y})"
        End Function
    End Structure

    Public Class Repository(Of T As {Class, New})
        Private ReadOnly items As New List(Of T)()
        Private ReadOnly gate As New Object()

        Default Public ReadOnly Property Item(index As Integer) As T
            Get
                Return items(index)
            End Get
        End Property

        Public Sub Add(item As T)
            SyncLock gate
                items.Add(item)
            End SyncLock
        End Sub

        Public Function Find(predicate As Func(Of T, Boolean)) As T
            For Each it As T In items
                If predicate(it) Then Return it
            Next
            Return Nothing
        End Function

        Public Iterator Function All() As IEnumerable(Of T)
            For i = 0 To items.Count - 1
                Yield items(i)
            Next i
        End Function

        Public Custom Event Added As EventHandler
            AddHandler(value As EventHandler)
                handlers.Add(value)
            End AddHandler
            RemoveHandler(value As EventHandler)
                handlers.Remove(value)
            End RemoveHandler
            RaiseEvent(sender As Object, e As EventArgs)
                For Each h In handlers
                    h.Invoke(sender, e)
                Next
            End RaiseEvent
        End Event

        Private handlers As New List(Of EventHandler)
    End Class

    Public Module Program
        Declare Function GetTickCount Lib "kernel32" () As Integer

        Private Const Limit As Integer = 10
        Dim total As Long = 0L

        Function Classify(n As Integer) As String
            Select Case n
                Case Is < 0
                    Return "negative"
                Case 0
                    Return "zero"
                Case 1 To 9, 11
                    Return "small"
                Case Else
                    Return "large"
            End Select
        End Function

        Async Function ComputeAsync(x As Integer) As Task(Of Integer)
            Await Task.Delay(1)
            Return x * 2
        End Function

        Sub Loops()
            Dim i As Integer = 0
            Do While i < Limit
                i += 1
                If i Mod 2 = 0 Then Continue Do
                total += i
            Loop
            Do
                i -= 1
            Loop Until i <= 0
            While i < 3
                i = i + 1
            End While
            For k As Integer = 10 To 0 Step -2
                If k = 4 Then Exit For
            Next
            Dim arr() As Integer = {1, 2, 3}
            Dim grid(2, 3) As Double
            ReDim Preserve arr(5)
            Erase grid
        End Sub

        Sub Main(args As String())
            Dim c As New Circle(2.5)
            Dim shapes As New List(Of Shape) From {c, New Circle(1)}
            Dim names = From s In shapes
                Where s.Area() > 1
                Order By s.Area() Descending
                Select s.Name
            Dim doubled = shapes.Select(Function(s) s.Area() * 2).ToList()
            Dim printer As Action(Of String) = Sub(msg) Console.WriteLine(msg)
            Dim multi = Function(a As Integer, b As Integer) As Integer
                Dim r = a * b
                Return r
            End Function
            AddHandler c.Changed, AddressOf OnShapeChanged
            AddHandler c.Changed, Sub(sender, e)
                Console.WriteLine("changed")
            End Sub
            Dim p = New Point(1, 2)
            Dim anon = New With {.Name = "x", Key .Id = 3}
            Dim text = If(args.Length > 0, args(0), "none")
            Dim maybe As Integer? = Nothing
            Dim value = If(maybe, 7)
            Dim hex = &HFF + &B1010 + &O17
            Dim d As Decimal = 1.5D
            Dim f = 2.0F
            Dim ch = "a"c
            Dim stamp = #2024-01-31#
            Dim big = 123456789UL
            Dim s1 = "He said ""hi"""
            Dim interp = $"{p.X:D3} and {text}"
            Dim longExpr = 1 +
                2 +
                3
            Dim explicitCont = 1 _
                + 2
            If TypeOf c Is Shape AndAlso Not c Is Nothing Then
                Console.WriteLine("shape")
            ElseIf c.Radius > 10 OrElse c.Radius < 0 Then
                Console.WriteLine("odd")
            Else
                Console.WriteLine("other")
            End If
            Try
                Dim x = CInt("42")
                Dim y = CType(x, Long)
                Dim z = DirectCast(CObj(c), Shape)
                Dim w = TryCast(z, Circle)
            Catch ex As FormatException When ex.Message IsNot Nothing
                Console.WriteLine(ex.Message)
            Catch
                Throw
            Finally
                Console.WriteLine("done")
            End Try
            Using ms As New IO.MemoryStream(), other = New IO.MemoryStream()
                c.Describe(New StringBuilder())
            End Using
            With c
                .Radius = 3
                .Tag = "big"
            End With
            Dim t = ComputeAsync(4).Result
            Call Loops()
            Console.WriteLine(Classify(5) & " " & names.Count().ToString())
            Console.WriteLine(GetType(Circle).Name)
            Dim tuple As (Integer, String) = (1, "one")
            Dim named = (Count:=2, Label:="two")
            Dim shifted = 1 << 3 >> 1
            Dim intDiv = 7 \ 2
            Dim lk = "abc" Like "a*"
        End Sub

        Private Sub OnShapeChanged(sender As Object, e As EventArgs)
            Console.WriteLine("changed: " & sender.ToString())
        End Sub
    End Module

End Namespace
