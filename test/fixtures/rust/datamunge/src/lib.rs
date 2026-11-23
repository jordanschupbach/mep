//! A tiny frame library for mep's Rust UI checks.

/// The result of a frame operation.
pub type Result<T> = std::result::Result<T, String>;

/// A table of named columns of numbers.
#[derive(Clone, Debug, Default)]
pub struct DataFrame {
    names: Vec<String>,
    columns: Vec<Vec<f64>>,
}

impl DataFrame {
    /// Creates an empty frame.
    pub fn new() -> Result<DataFrame> {
        Ok(DataFrame::default())
    }

    /// Adds a column.
    pub fn add_column(&mut self, name: &str, values: Vec<f64>) {
        self.names.push(name.to_string());
        self.columns.push(values);
    }

    /// The number of rows.
    pub fn nrows(&self) -> usize {
        self.columns.first().map_or(0, |c| c.len())
    }

    /// Sorts the rows by one column.
    ///
    /// # Arguments
    ///
    /// - `column`: the column's name.
    pub fn sort_by(&self, column: &str) -> Result<DataFrame> {
        let k = self.names.iter().position(|n| n == column).ok_or(format!("no column {column}"))?;
        let mut order: Vec<usize> = (0..self.nrows()).collect();
        order.sort_by(|&a, &b| self.columns[k][a].total_cmp(&self.columns[k][b]));
        let columns = self.columns.iter().map(|c| order.iter().map(|&i| c[i]).collect()).collect();
        Ok(DataFrame { names: self.names.clone(), columns })
    }

    /// The value at `row` of `column`.
    pub fn get(&self, column: &str, row: usize) -> Option<f64> {
        let k = self.names.iter().position(|n| n == column)?;
        self.columns[k].get(row).copied()
    }
}

/// A few rows of Fisher's iris data.
pub fn iris() -> DataFrame {
    let mut df = DataFrame::default();
    df.add_column("sepal_length", vec![5.1, 7.0, 6.3, 4.9]);
    df
}

#[cfg(test)]
mod tests {
    #[test]
    fn sorts() {
        let df = super::iris().sort_by("sepal_length").unwrap();
        assert_eq!(df.get("sepal_length", 0), Some(4.9));
    }
}
