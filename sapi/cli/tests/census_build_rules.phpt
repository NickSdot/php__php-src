--TEST--
Census exports deterministic function and Composer rules from the isolated build
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
function rules(): string {
    $process = proc_open([PHP_BINARY, '--census', '--build-rules'], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $stdout = stream_get_contents($pipes[1]);
    $stderr = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    if (proc_close($process) !== 0 || $stderr !== '') {
        throw new RuntimeException('Census could not export its build rules');
    }
    return $stdout;
}

$original = rules();
var_dump($original === rules());
$rules = json_decode($original, true, flags: JSON_THROW_ON_ERROR);
var_dump($rules['php_version'] === PHP_VERSION);
$functions = $rules['functions'];
$names = array_keys($functions);
$sorted = $names;
sort($sorted, SORT_STRING);
var_dump($sorted === $names);
var_dump(isset($functions['is_int'], $functions['is_integer']));
var_dump(array_key_exists('zend_test_void_return', $functions));

foreach (['is_a', 'is_subclass_of', 'sprintf'] as $name) {
    $reflection = new ReflectionFunction($name);
    $parameters = $reflection->getParameters();
    foreach ($functions[$name] as $i => $rule) {
        $parameter = $parameters[$i];
        if ($rule['name'] !== $parameter->getName()
            || $rule['optional'] !== $parameter->isOptional()
            || $rule['variadic'] !== $parameter->isVariadic()) {
            throw new RuntimeException('Incorrect generated parameter rule');
        }
    }
}
var_dump($functions['is_a'][2]['default_expression']);
var_dump($functions['is_subclass_of'][2]['default_expression']);
var_dump($functions['sprintf'][1]['variadic']);

$manifest = json_decode(file_get_contents(__DIR__ . '/../census_composer_releases.json'),
    true, flags: JSON_THROW_ON_ERROR);
foreach ($manifest as &$release) {
    unset($release['repository']);
}
unset($release);
var_dump($manifest === $rules['composer_releases']);
?>
--EXPECT--
bool(true)
bool(true)
bool(true)
bool(true)
bool(false)
string(5) "false"
string(4) "true"
bool(true)
bool(true)
