--TEST--
Census preserves joint argument facts and class-name forms without private symbols
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_call_facts_fixture';
mkdir($root);
file_put_contents($root . '/fixture.php', <<<'PHP'
<?php
namespace PrivateNamespaceCanary {
    use function is_subclass_of as PrivateFunctionAliasCanary;
    use PrivateVendorCanary\PrivateImportedClassCanary as PrivateClassAliasCanary;
    use PrivateVendorCanary\PrivatePrefixCanary as PrivatePrefixAliasCanary;
    function is_a(...$PrivateParameterCanary) {}

    is_a('PrivateLiteralCanary', 'A', true);
    \is_a('', 'A', false);
    \is_a('', 'A', false);
    \is_a('X', 'A');
    PrivateFunctionAliasCanary('', 'A', allow_string: false);
    \is_subclass_of('PrivateLiteralCanary', 'A');
    \is_subclass_of(...$PrivateArgumentsCanary);

    PrivateClassAliasCanary::class;
    PrivatePrefixAliasCanary\PrivateSuffixCanary::class;
    namespace\PrivateRelativeCanary::class;
    \PrivateVendorCanary\PrivateAbsoluteCanary::class;
    $PrivateObjectCanary::class;
    class PrivateClassCanary {
        function name() {
            return self::class;
        }
    }
}
PHP);

$process = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
$stdout = stream_get_contents($pipes[1]);
$stderr = stream_get_contents($pipes[2]);
fclose($pipes[1]);
fclose($pipes[2]);
var_dump(proc_close($process), $stderr, str_contains($stdout, 'Canary'));
$report = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
var_dump($report['coverage']['application']['unresolved_calls']);
foreach ($report['application']['functions'] as $name => $facts) {
    $default = (new ReflectionFunction($name))->getParameters()[2]->getDefaultValue();
    printf("%s default=%s\n", $name, $default ? 'true' : 'false');
    foreach ($facts['calls'] as $call) {
        [$object, $class, $flag] = $call['arguments'];
        printf("%s %s %s %s %s\n", $call['count'], $call['resolution'],
            $object['traits'][0], $flag['form'], $flag['traits'][0] ?? '-');
    }
}
foreach ($report['application']['class_name_resolution'] as $use) {
    printf("%s %s %s %s\n", $use['operand'], $use['name_form'], $use['import_match'], $use['resolution']);
}
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_call_facts_fixture';
unlink($root . '/fixture.php');
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(false)
string(3) "2-5"
is_a default=false
2-5 confirmed zero_bytes positional false
1 confirmed one_byte omitted -
is_subclass_of default=true
1 confirmed zero_bytes named false
1 confirmed multiple_bytes omitted -
name unqualified class ambiguous
name qualified prefix ambiguous
name fully_qualified none ambiguous
name relative none ambiguous
self not_applicable none unknown
object_expression not_applicable none unknown
