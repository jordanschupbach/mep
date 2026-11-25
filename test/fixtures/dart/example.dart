// CMD: dart run example.dart
import 'package:mini/mini.dart';

String twice(String s) => '$s$s';

void main() {
  final df = DataFrame([1.0, 2.0], ['x']);
  final picked = df.select(['x'])!;
  print(picked.nrows());
  var total = 0;
  for (final name in df.names) {
    total += name.length;
  }
  final csv = DataFrame.readCsv('a.csv', sep: ';');
  print('${df.nrows()} $total ${add(1, 2)} ${csv?.nrows()}');
  print(Color.red.hex() + twice('a') + df.describe() + version + Order.lex.value.toString());
}
