--TEST--
Census keeps statically proven array-offset types and access context together
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_array_offsets_fixture';
mkdir($root);
file_put_contents($root . '/sample.php', <<<'PHP'
<?php
namespace PrivateNamespaceCanary;
$read = [0][null];
$read = (new \ArrayObject())[false];
$privateArrayCanary[null] = "PrivateLiteralCanary";
$privateArrayCanary[] = 0;
$privateArrayCanary[$dynamic][false] = 0;
isset($privateArrayCanary[null]);
unset($privateArrayCanary['PrivateKeyCanary']);
$reference =& $privateArrayCanary[1];
\array_key_exists(array: [], key: null);
array_key_exists(null, []);
PHP);

$process = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
$stdout = stream_get_contents($pipes[1]);
$stderr = stream_get_contents($pipes[2]);
fclose($pipes[1]);
fclose($pipes[2]);
var_dump(proc_close($process), $stderr, stripos($stdout, 'canary') === false);
$report = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
var_dump($report['coverage']['application']['families']['array_offsets']);
foreach ($report['application']['array_offsets'] as $row) {
    echo $row['operation'], ' ', implode('|', $row['container_types']), ' ',
        implode('|', $row['key_types']), ' ', $row['count'], "\n";
}
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_array_offsets_fixture';
unlink($root . '/sample.php');
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(true)
string(7) "partial"
read array null 1
read object bool 1
write unknown unknown 2-5
write unknown null 1
write unknown bool 1
isset unknown null 1
unset unknown string 1
reference unknown int 1
array_key_exists array null 1
