// CMD: just TARGET=lm_ex run-swift
// DataFrame basics against the binding in Sources/Datamunge.
import Datamunge
#if canImport(Glibc)
import Glibc
#else
import Darwin
#endif

/// Describes a frame in one line.
func summarize(_ df: DataFrame, rows n: Int = 5) throws -> String {
    return "\(try df.nrows()) rows, showing \(n)"
}

do {
    let sales = try DataFrame()
    try sales.addStringColumn("region", ["north", "south"])
    let top = try sales.select(["region"])!.sortBy("region")
    for col in try sales.columns() {
        print(try col.mean())
    }
    let iris = try Data.iris()!
    if let csv = try readCsv("x.csv") {
        print(try summarize(csv, rows: 3))
    }
    let model = try Lm(iris, "Sepal.Length ~ Petal.Length")
    try model.printSummary()
    print(top as Any, iris)
} catch {
    print(error)
    exit(1)
}
