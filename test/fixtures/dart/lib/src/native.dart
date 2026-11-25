part of '../mini.dart';

/// A handle on a native object.
abstract class NativeObject {
  NativeObject._wrap(this._handle);

  final _Handle _handle;

  /// Releases the native object.
  void close() {}
}

class _Handle {
  _Handle.empty();
}

class _Call {
  _Call(int id);

  void object(Object o) {}

  DataFrame? run() => null;
}
