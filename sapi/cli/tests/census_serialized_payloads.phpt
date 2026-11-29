--TEST--
Census recognizes uppercase-S grammar in literal unserialize arguments without decoding values
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_serialized_payloads_fixture';
mkdir($root);
$file = $root . '/PrivatePayloadCanary.php';

function scan_payloads(string $root): array {
    $child = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $stdout = stream_get_contents($pipes[1]);
    $stderr = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    if (proc_close($child) !== 0 || $stderr !== '' || stripos($stdout, 'canary') !== false) {
        throw new RuntimeException('Unexpected Census output');
    }
    $report = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
    return $report['application']['functions']['unserialize']['calls'] ?? [];
}

$class = 'PrivateClassCanary';
$marker = 'S:1:"x";';
$cases = [
    'direct' => 'S:3:"\61\62\63";',
    'array-key' => 'a:1:{S:1:"x";i:1;}',
    'nested-object' => 'a:1:{i:0;O:' . strlen($class) . ':"' . $class . '":1:{s:1:"k";S:1:"x";}}',
    'ordinary-string' => serialize($marker),
    'embedded-zero' => "s:3:\"a\0b\";",
    'opaque-custom-object' => 'C:' . strlen($class) . ':"' . $class . '":' . strlen($marker) . ':{' . $marker . '}',
    'scalar' => 'N;',
    'finite-float' => 'd:+1.2E-03;',
    'negative-infinity' => 'd:-INF;',
    'reference' => 'a:2:{i:0;s:1:"x";i:1;R:2;}',
    'enum' => 'E:9:"Example:A";',
    'bad-hex' => 'S:1:"\6z";',
    'wrong-length' => 'S:2:"x";',
    'wrong-count' => 'a:2:{i:0;S:1:"x";}',
    'invalid-key' => 'a:1:{N;S:1:"x";}',
    'trailing' => $marker . 'N;',
    'depth-limit' => str_repeat('a:1:{i:0;', 34) . $marker . str_repeat('}', 34),
    'node-limit' => 'a:600:{' . str_repeat('i:0;N;', 600) . '}',
    'byte-limit' => 's:65536:"' . str_repeat('x', 65536) . '";',
];
foreach ($cases as $label => $literal) {
    file_put_contents($file, "<?php \\unserialize(data: '" . addcslashes($literal, "\\'") . "');");
    [$call] = scan_payloads($root);
    echo $label, ' ', $call['arguments'][0]['traits'][1] ?? 'unknown', "\n";
}

file_put_contents($file, '<?php unserialize($unknown);');
[$call] = scan_payloads($root);
echo 'dynamic ', $call['arguments'][0]['traits'][1] ?? 'unknown', "\n";
file_put_contents($file, <<<'PHP'
<?php
namespace PrivateScopeCanary;
function unserialize($value) {}
unserialize('S:1:"x";');
PHP);
echo 'shadowed ', count(scan_payloads($root)), "\n";
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_serialized_payloads_fixture';
unlink($root . '/PrivatePayloadCanary.php');
rmdir($root);
?>
--EXPECT--
direct serialized_uppercase_s
array-key serialized_uppercase_s
nested-object serialized_uppercase_s
ordinary-string serialized_no_uppercase_s
embedded-zero serialized_no_uppercase_s
opaque-custom-object serialized_no_uppercase_s
scalar serialized_no_uppercase_s
finite-float serialized_no_uppercase_s
negative-infinity serialized_no_uppercase_s
reference serialized_no_uppercase_s
enum serialized_no_uppercase_s
bad-hex unknown
wrong-length unknown
wrong-count unknown
invalid-key unknown
trailing unknown
depth-limit unknown
node-limit unknown
byte-limit unknown
dynamic unknown
shadowed 0
