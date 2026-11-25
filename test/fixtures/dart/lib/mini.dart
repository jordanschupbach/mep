// A datamunge-shaped binding: classes over NativeObject with dartdoc comments.

/// The Dart interface to the mini library.
library;

import 'dart:math' as math;

part 'src/native.dart';

/// Orderings, as an extension type over the value.
extension type const Order(int value) {
  /// The lexicographic order.
  static const lex = Order(0);

  /// Degree first.
  static const grlex = Order(1);
}

/// A table of named columns.
///
/// Wraps the C++ class `mini::DataFrame`; see [DataFrame.select].
class DataFrame extends NativeObject {
  DataFrame._wrap(super._handle) : super._wrap();

  /// Copy a numeric vector into a one-column DataFrame.
  ///
  /// Parameters:
  ///
  /// - [values]: Copied row values.
  /// - [names]: Exactly one column name.
  DataFrame([List<double>? values, List<String>? names]) : super._wrap(_Handle.empty());

  /// Reads a CSV file.
  static DataFrame? readCsv(String path, {String sep = ',', bool header = true}) => null;

  /// The number of rows.
  int nrows() => 0;

  /// Keeps only the named columns.
  ///
  /// Calls the C++ method `mini::DataFrame::select`.
  DataFrame? select(List<String> selectedColumns) {
    final $c = _Call(12)..object(this);
    return $c.run();
  }

  /// The column names.
  List<String> get names => const [];

  /// Adds a numeric column.
  void addNumericColumn(String name, List<double> values, [List<int>? validMask]) {}

  /// A square root, for the tests.
  double root(double x) => math.sqrt(x);
}

/// Statistics on a vector.
mixin Summary on NativeObject {
  /// The mean.
  double mean() => 0;
}

/// A column of numbers.
final class Column extends NativeObject with Summary {
  Column._wrap(super._handle) : super._wrap();

  /// The column's length.
  int get length => 0;
}

/// Colors.
enum Color {
  /// Red.
  red,
  green,
  blue;

  /// The color's hex.
  String hex() => '#000';
}

/// Adds two numbers.
///
/// ```
/// add(1, 2); // 3
/// ```
int add(int a, int b) => a + b;

/// The library's version.
const String version = '1.0';

/// Callbacks.
typedef Callback = void Function(int code);

/// Extra methods on [DataFrame].
extension DataFrameExtras on DataFrame {
  /// The frame as text.
  String describe() => 'frame';
}
