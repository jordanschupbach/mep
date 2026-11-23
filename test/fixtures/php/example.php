<?php
// CMD: just TARGET=lm_ex run-php

declare(strict_types=1);

require_once __DIR__ . '/lib/binding.php';

use Datamunge\DataFrame;
use Datamunge\Data\Samples;
use function Datamunge\read_csv;

$sales = new DataFrame();
$sales->addStringColumn('region', ['north', 'south']);
$top = $sales->select(['region'])->sortBy('region');

foreach ($sales->columns() as $col) {
    echo $col->mean(), "\n";
}

$iris = Samples::iris();
$csv = read_csv('x.csv');

/** @var DataFrame $other */
$other = make_frame();

function summarize(DataFrame $df, int $n = 5): string
{
    return $df->describe();
}

echo summarize($top, 3), "\n";
