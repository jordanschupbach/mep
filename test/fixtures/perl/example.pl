# CMD: just TARGET=lm_ex run-perl
# A datamunge-shaped example.
use strict;
use warnings;

use lib 'lib';
use Binding qw(:all);

my $sales = Binding::DataFrame->new();
my $top = $sales->select(['region'])->sort_by('region', 0);
print "rows: ", $top->nrows(), "\n";

my $mean = $sales->column('sales')->mean();

sub summarize {
  my ($df, $n) = @_;
  # the first rows
  return $df->select(['region']);
}

my $csv = Binding::read_csv('x.csv');
print summarize($top, 3), "\n";
