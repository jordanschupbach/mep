<?php

declare(strict_types=1);

// A datamunge-shaped binding: braced namespaces whose bodies are not
// indented, FFI-backed classes with PHPDoc carrying Markdown.

namespace Datamunge {

/**
 * Base of every object backed by a native handle.
 */
abstract class NativeObject
{
    protected ?\FFI\CData $handle = null;

    /** Whether the native handle is still alive. */
    public function isValid(): bool
    {
        return $this->handle !== null;
    }
}

/**
 * The kinds of column a DataFrame holds.
 */
enum ColumnType: int
{
    case Int64 = 0;
    case Float64 = 1;
    case String = 2;
}

interface Describable
{
    /** A one-line description. */
    public function describe(): string;
}

trait Counts
{
    /** The number of rows. */
    public function rowCount(): int
    {
        return 0;
    }
}

/**
 * A table of named, typed columns.
 *
 * **Example**
 *
 * ```php
 * $df = new DataFrame();
 * $df->addStringColumn('name', ['a', 'b']);
 * ```
 */
final class DataFrame extends NativeObject implements \Stringable, Describable
{
    use Counts;

    public const MAX_COLUMNS = 4096;

    /** @var list<string> The column names, in order. */
    public array $names = [];

    public function __construct(private readonly string $label = '')
    {
    }

    /**
     * Adds a column of strings.
     *
     * @param string $name The column's name.
     * @param list<string> $values The values, one per row.
     * @return static This frame, for chaining.
     */
    public function addStringColumn(string $name, array $values): static
    {
        $this->names[] = $name;
        return $this;
    }

    /**
     * Keeps only the named columns.
     *
     * @param list<string> $selectedColumns The columns to keep, in order.
     * @return DataFrame|null The new frame, or null when a column is missing.
     */
    public function select(array $selectedColumns): ?DataFrame
    {
        return new DataFrame();
    }

    /**
     * Sorts the rows by a column.
     *
     * @param string $column The column to sort by.
     * @param bool $ascending Ascending (the default) or descending.
     */
    public function sortBy(string $column, bool $ascending = true): DataFrame
    {
        return $this;
    }

    /** The column called `$name`. */
    public function column(string $name): Column
    {
        return new Column();
    }

    /** @return list<Column> */
    public function columns(): array
    {
        return [];
    }

    public static function fromCsv(string $path): self
    {
        return new self();
    }

    public function describe(): string
    {
        return 'DataFrame';
    }

    public function __toString(): string
    {
        return $this->label;
    }

    private function secret(): void
    {
    }
}

/**
 * One column of a DataFrame.
 */
class Column
{
    /** The column's type. */
    public ColumnType $type = ColumnType::String;

    /** The arithmetic mean of the values. */
    public function mean(): float
    {
        return 0.0;
    }
}

/**
 * Reads a CSV file into a DataFrame.
 */
function read_csv(string $path, string $separator = ','): DataFrame
{
    return DataFrame::fromCsv($path);
}

const VERSION = '1.0';

}

namespace Datamunge\Data {

/** Built-in sample data sets. */
class Samples
{
    /** The iris data set. */
    public static function iris(): \Datamunge\DataFrame
    {
        return new \Datamunge\DataFrame();
    }
}

}
