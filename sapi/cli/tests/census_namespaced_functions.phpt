--TEST--
Census resolves registered namespaced functions through group imports and namespace prefixes
--EXTENSIONS--
dom
simplexml
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows' || !function_exists('Dom\import_simplexml')) {
    die('skip requires POSIX and the namespaced DOM function');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_namespaced_functions_fixture';
mkdir($root);
file_put_contents($root . '/source.php', <<<'PHP'
<?php
namespace PrivateNamespaceCanary {
    use function Dom\{import_simplexml as PrivateFunctionCanary};
    use Dom as PrivatePrefixCanary;
    PrivateFunctionCanary($privateNode);
    PrivatePrefixCanary\import_simplexml(PrivateCallCanary());
    \Dom\import_simplexml(new PrivateClassCanary());
}
namespace Dom {
    namespace\import_simplexml($privateNode->privateProperty);
    import_simplexml(PrivateConstantCanary);
}
PHP);
$process = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
$stdout = stream_get_contents($pipes[1]);
$stderr = stream_get_contents($pipes[2]);
fclose($pipes[1]);
fclose($pipes[2]);
var_dump(proc_close($process), $stderr, str_contains($stdout, 'Canary'));
$report = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
$functions = $report['application']['functions'];
var_dump(array_keys($functions));
$forms = array_column(array_column($functions['Dom\import_simplexml']['calls'], 'arguments'), 0);
$expressions = array_column($forms, 'expression');
sort($expressions);
echo implode(' ', $expressions), "\n";
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_namespaced_functions_fixture';
unlink($root . '/source.php');
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(false)
array(1) {
  [0]=>
  string(20) "Dom\import_simplexml"
}
call constant new property variable
