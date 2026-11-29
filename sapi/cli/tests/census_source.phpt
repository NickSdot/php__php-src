--TEST--
Census retains approved source facts and reports incomplete coverage
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_source_fixture';
mkdir($root);
file_put_contents($root . '/01_PrivateFilenameCanary.php', <<<'PHP'
<?php
namespace PrivateNamespaceCanary;
class PrivateClassCanary {
    const namespace = 'PrivateLiteralCanary';
    const NAMESPACE = 'https://PrivateDomainCanary.invalid';
}
// The text (integer) and (int) in this comment are not casts.
echo "(integer) namespace";
$one = (int) 1;
$alias = ( INTEGER ) 1;
file_put_contents(__DIR__ . '/execution-canary', 'executed');
PHP);
file_put_contents($root . '/02_invalid.php', "<?php \$x = (int) 1; function PrivateParseCanary(");
file_put_contents($root . '/03_valid.php', '<?php $two = (int) 2;');
file_put_contents($root . '/unsupported.phtml', '<?php $ignored = (integer) 3;');

$process = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
$stdout = stream_get_contents($pipes[1]);
$stderr = stream_get_contents($pipes[2]);
fclose($pipes[1]);
fclose($pipes[2]);

var_dump(proc_close($process));
var_dump($stderr);
var_dump(str_contains($stdout, 'Canary'));
var_dump(file_exists($root . '/execution-canary'));
$report = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
var_dump($report['php_version'] === PHP_VERSION);
var_dump(array_intersect_key($report['application']['syntax'], array_flip(['(int)', '(integer)'])));
var_dump($report['application']['keyword_matches']);
$coverage = $report['coverage']['application'];
var_dump($coverage['files_discovered'], $coverage['files_parsed'], $coverage['files_failed'], $coverage['files_skipped']);
var_dump($coverage['complete'], $coverage['families']['syntax'], $coverage['families']['methods']);
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_source_fixture';
foreach (glob($root . '/*') as $file) {
    unlink($file);
}
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(false)
bool(false)
bool(true)
array(2) {
  ["(int)"]=>
  string(3) "2-5"
  ["(integer)"]=>
  string(1) "1"
}
array(1) {
  ["namespace"]=>
  array(2) {
    ["class_constant_exact"]=>
    string(1) "1"
    ["class_constant_case_variant"]=>
    string(1) "1"
  }
}
string(3) "2-5"
string(3) "2-5"
string(1) "1"
string(1) "1"
bool(false)
string(7) "partial"
string(7) "partial"
