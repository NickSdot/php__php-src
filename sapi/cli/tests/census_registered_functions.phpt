--TEST--
Census uses the build's registered signatures for direct calls, variations and aliases
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_registered_functions_fixture';
mkdir($root);
file_put_contents($root . '/source.php', <<<'PHP'
<?php
namespace {
    \strlen('PrivateValueCanary');
    $callable = \strlen(...);
    \sprintf('%s:%d', 'PrivateValueCanary', 1024);
    \round(num: -12, precision: 0);
    \is_int(0);
    \is_integer(2);
    \array_key_exists(null, []);
    \zend_test_void_return();
}
namespace PrivateNamespaceCanary {
    use function strlen as PrivateAliasCanary;
    function strlen($private) {}
    strlen('private');
    PrivateAliasCanary('A');
    private_callee_canary();
}
PHP);
$process = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
$stdout = stream_get_contents($pipes[1]);
$stderr = stream_get_contents($pipes[2]);
fclose($pipes[1]);
fclose($pipes[2]);
var_dump(proc_close($process), $stderr, stripos($stdout, 'canary') === false);
$report = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
$functions = $report['application']['functions'];
echo implode(' ', array_keys($functions)), "\n";
var_dump($report['coverage']['application']['unresolved_calls']);
var_dump($functions['strlen']['other_uses']);

foreach ($functions as $name => $uses) {
    $parameters = (new ReflectionFunction($name))->getParameters();
    foreach ($uses['calls'] as $call) {
        $parts = [];
        foreach ($call['arguments'] as $i => $fact) {
            $parameter = $parameters[min($i, count($parameters) - 1)];
            if ($fact['parameter'] !== $parameter->getName()) {
                throw new RuntimeException('Unexpected parameter name');
            }
            $position = isset($fact['variadic_index']) ? '#' . $fact['variadic_index'] : '';
            $category = $fact['traits'][0] ?? $fact['types'][0] ?? '';
            $parts[] = $fact['form'] . $position . ($category !== '' ? ':' . $category : '');
        }
        echo $name, ' ', implode(' ', $parts), "\n";
    }
}
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_registered_functions_fixture';
unlink($root . '/source.php');
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(true)
array_key_exists is_int is_integer round sprintf strlen
string(1) "1"
array(1) {
  ["first_class_callable"]=>
  string(1) "1"
}
array_key_exists positional:null positional:array
is_int positional:integer_zero
is_integer positional:integer_1_255
round named:integer_negative named:integer_zero omitted
sprintf positional:multiple_bytes positional#0:multiple_bytes positional#1:integer_above_255
strlen positional:one_byte
strlen positional:multiple_bytes
