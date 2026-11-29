--TEST--
Census reports methods and symbol uses of registered classes with proven receivers
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_method_symbols_fixture';
mkdir($root);
file_put_contents($root . '/source.php', <<<'PHP'
<?php
namespace PrivateNamespaceCanary;

use DateTimeImmutable as PrivateClockCanary;
use const PHP_VERSION_ID as PrivateVersionCanary;

#[\Deprecated]
function privateNameCanary(?PrivateClockCanary $privateArgument): \Countable|\RoundingMode {}
class PrivateTypeCanary extends PrivateClockCanary implements \Countable {}

$one = new PrivateClockCanary('PrivateLiteralCanary');
(new PrivateClockCanary())->format('PrivateFormatCanary');
PrivateClockCanary::createFromFormat(format: 'Y', datetime: '2026');
PrivateClockCanary::createFromFormat(...);
PrivateClockCanary::format('PrivateNonStaticCanary');
$privateReceiverCanary->format('PrivateUnresolvedCanary');
$one instanceof PrivateClockCanary;
\DateTimeInterface::RFC3339;
PrivateVersionCanary;
PrivateClockCanary::class;
PHP);

function runCensus(string ...$arguments): string {
    $process = proc_open([PHP_BINARY, '--census', ...$arguments], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $stdout = stream_get_contents($pipes[1]);
    $stderr = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    if (proc_close($process) !== 0 || $stderr !== '') {
        throw new RuntimeException('Census failed');
    }
    return $stdout;
}
$stdout = runCensus('export', $root);
var_dump(str_contains($stdout, 'Canary'));
$report = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
$rules = json_decode(runCensus('--build-rules'), true, flags: JSON_THROW_ON_ERROR);
$application = $report['application'];
var_dump($report['coverage']['application']['unresolved_calls']);
foreach ($application['methods'] as $name => $entry) {
    $parameters = array_column($rules['methods'][$name], 'name');
    foreach ($entry['calls'] as $call) {
        if (array_column($call['arguments'], 'parameter') !== $parameters) {
            throw new RuntimeException('Method facts disagree with registered signature');
        }
        echo $name, ' ', $call['receiver'], ' ', implode(',', array_column($call['arguments'], 'form')), "\n";
    }
    foreach ($entry['other_uses'] as $use => $count) {
        echo $name, ' ', $use, ' ', $count, "\n";
    }
}
foreach ($application['symbols'] as $family => $members) {
    foreach ($members as $name => $uses) {
        if (!in_array($name, $rules['symbols'][$family], true)) {
            throw new RuntimeException('Symbol fact is outside the registered rules');
        }
        foreach ($uses as $use => $count) {
            echo $family, ' ', $name, ' ', $use, ' ', $count, "\n";
        }
    }
}
foreach ($application['class_name_resolution'] as $fact) {
    echo $fact['operand'], ' ', $fact['name_form'], ' ', $fact['import_match'], ' ', $fact['resolution'], "\n";
}
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_method_symbols_fixture';
unlink($root . '/source.php');
rmdir($root);
?>
--EXPECT--
bool(false)
string(3) "2-5"
DateTimeImmutable::__construct DateTimeImmutable omitted,omitted
DateTimeImmutable::__construct DateTimeImmutable positional,omitted
DateTimeImmutable::createFromFormat DateTimeImmutable named,named,omitted
DateTimeImmutable::createFromFormat first_class_callable 1
DateTimeImmutable::format DateTimeImmutable positional
classes DateTimeImmutable instantiate 2-5
classes DateTimeImmutable extends 1
classes DateTimeImmutable type_reference 1
classes DateTimeImmutable instanceof 1
interfaces Countable implements 1
interfaces Countable type_reference 1
enums RoundingMode type_reference 1
constants PHP_VERSION_ID read 1
class_constants DateTimeInterface::RFC3339 read 1
attributes Deprecated applied 1
name unqualified class known_class
