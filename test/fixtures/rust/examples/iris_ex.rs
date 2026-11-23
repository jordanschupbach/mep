use datamunge::*;

/// Prints the iris frame's smallest sepal length.
fn main() -> Result<()> {
    let df = iris();
    let sorted = df.sort_by("sepal_length")?;
    println!("rows {} first {}", sorted.nrows(), sorted.get("sepal_length", 0).unwrap_or(0.0));
    Ok(())
}
