--TEST--
Census binds ob_start callbacks to bounded return and output facts
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_output_callbacks_fixture';
mkdir($root);
file_put_contents($root . '/PrivateSourceCanary.php', <<<'PHP'
<?php
namespace {
    ob_start();
    ob_start('PrivateMissingCanary');
    ob_start('PrivateConditionalCanary');
    ob_start($unknown);
    ob_start(function () { return 'PrivateLiteralCanary'; });
    ob_start(callback: function () { echo 'PrivateOutputCanary'; });
    ob_start(callback: 'PrivateDuplicateCanary');
    ob_start(static fn () => 42);
    ob_start(static fn () => print('PrivatePrintCanary'));
    ob_start(static function () { yield 1; });
    ob_start(fn () => (string) $dynamic());
    ob_start(function ($condition) { if ($condition) { return true; } });
    ob_start(function () {
        (static fn () => print('PrivateNestedCanary'));
        return false;
    });
    ob_start('PrivateBoundCanary');
    ob_start(PrivateBoundCanary(...));
    ob_start(function () { \PrivateTwoHopCanary(); return 1; });
    function PrivateBoundCanary() { \PrivateWriterCanary(); return 7; }
    function PrivateTwoHopCanary() { \PrivateWriterCanary(); }
    function PrivateWriterCanary() { echo 'PrivateHelperCanary'; }
    function PrivateDuplicateCanary() { return 1; }
    function PrivateDuplicateCanary() { echo 'PrivateHelperCanary'; }
    if ($condition) {
        function PrivateConditionalCanary() { return []; }
    }
}
namespace PrivateNamespaceCanary {
    function ob_start($callback) {}
    ob_start(static fn () => 1.5);
}
PHP);
file_put_contents($root . '/wide.php', "<?php ob_start(function () {\n" . str_repeat("echo 'x';\n", 600) . "return []; });\n");

$child = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
$stdout = stream_get_contents($pipes[1]);
$stderr = stream_get_contents($pipes[2]);
fclose($pipes[1]);
fclose($pipes[2]);
var_dump(proc_close($child), $stderr, stripos($stdout, 'canary') === false);
$report = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
var_dump($report['coverage']['application']['files_failed']);
$shapes = [];
foreach ($report['application']['functions']['ob_start']['calls'] as $row) {
    $argument = $row['arguments'][0];
    $effect = $row['relations'][0] ?? null;
    $shape = $effect ? json_encode([$effect['return_types'], $effect['direct_output'], $effect['transitive_output'], $effect['fallthrough']]) : '-';
    $shapes[] = implode('|', [$argument['form'], $argument['expression'] ?? '-', $shape, $row['count']]);
}
sort($shapes, SORT_STRING);
echo implode("\n", $shapes), "\n";
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_output_callbacks_fixture';
unlink($root . '/PrivateSourceCanary.php');
unlink($root . '/wide.php');
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(true)
string(1) "0"
named|closure|[["null"],true,false,true]|1
named|literal|-|1
omitted|-|-|1
positional|closure|-|1
positional|closure|[["bool"],false,false,false]|1
positional|closure|[["bool"],false,false,null]|1
positional|closure|[["int"],false,false,false]|1
positional|closure|[["int"],false,null,false]|1
positional|closure|[["int"],false,true,false]|1
positional|closure|[["int"],true,false,false]|1
positional|closure|[["string"],false,false,false]|1
positional|closure|[["string"],false,null,false]|1
positional|closure|[["unknown"],true,null,null]|1
positional|literal|-|2-5
positional|literal|[["int"],false,true,false]|1
positional|variable|-|1
