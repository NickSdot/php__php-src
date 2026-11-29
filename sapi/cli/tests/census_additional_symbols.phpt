--TEST--
Census identifies registered properties, predefined variables, and literal stream selectors
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_additional_symbols_fixture';
mkdir($root);
file_put_contents($root . '/app.php', <<<'PHP'
<?php
namespace PrivateNamespaceCanary;
use Attribute as BuiltInAttribute;

$flags = (new BuiltInAttribute())->flags;
isset((new \Attribute())->flags);
(new \Exception())->message;
(new \stdClass())->flags;
\Attribute::$flags;
(new \Attribute())->PrivateMemberCanary;

echo $argc, $argv[0], $http_response_header[0], $PrivateVariableCanary;
$_GET['PrivateArrayKeyCanary'] = 1;
isset($_SERVER['PrivateServerKeyCanary']);
unset($_ENV['PrivateEnvKeyCanary']);
$reference =& $_COOKIE;

\file_get_contents(filename: 'DATA://text/plain,PrivateDataCanary');
\file_get_contents('data:text/plain,PrivateDataCanary');
\fopen(mode: 'r+', filename: 'PHP://memory');
\copy(to: 'php://temp', from: 'file:///PrivatePathCanary');
\fopen('phar://PrivateArchiveCanary', $mode);
include 'file:///PrivateIncludeCanary';
eval('php://PrivateEvalCanary');
\strlen('ftp://PrivateUnrelatedCanary.invalid/');
fopen('ftp://PrivateNamespaceFallbackCanary.invalid/', 'r');
\fopen('PrivateSchemeCanary://PrivateHostCanary.invalid/', 'r');
\fopen("http://PrivateNulCanary.invalid/\0", 'r');

\stream_filter_append(params: (object) [], filter_name: 'convert.BASE64-ENCODE', stream: $stream);
\stream_filter_append($stream, 'convert.base64-encode', params: []);
\stream_filter_append($stream, 'convert.PrivateFilterCanary', params: new \stdClass());
\stream_filter_append($stream, 'bzip2.compress', params: new \stdClass());
\stream_filter_append($stream, 'bzip2.decompress', params: $unknown);
\stream_filter_prepend($stream, 'bzip2.compress', params: []);
\stream_filter_prepend($stream, 'bzip2.decompress', params: new \stdClass());
\stream_filter_prepend($stream, 'zlib.INFLATE', params: (object) []);
\stream_filter_prepend($stream, 'ZLIB.inflate', params: (object) []);
\strlen('dechunk');
\stream_filter_prepend($stream, 'dechunk');
\file_put_contents(__DIR__ . '/PrivateExecutionSentinelCanary', 'ran');
PHP);

function censusChild(string ...$args): string {
    $child = proc_open([PHP_BINARY, '--census', ...$args], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $out = stream_get_contents($pipes[1]);
    $err = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    if (proc_close($child) !== 0 || $err !== '') {
        throw new RuntimeException($err);
    }
    return $out;
}

function check(bool $pass, string $label): void {
    if (!$pass) {
        throw new RuntimeException($label);
    }
    echo $label, "\n";
}

$rules = json_decode(censusChild('--build-rules'), true, flags: JSON_THROW_ON_ERROR);
$json = censusChild('export', $root);
$report = json_decode($json, true, flags: JSON_THROW_ON_ERROR);
$symbols = $report['application']['symbols'];
check($report['coverage']['application']['files_parsed'] === '1', 'Parsed fixture');
check($symbols['properties'] === ['Attribute::$flags' => ['read' => '1', 'isset' => '1']],
    'Properties require a known public member and the correct access form');
check($symbols['variables'] === [
    '$_COOKIE' => ['reference' => '1'],
    '$_ENV' => ['unset' => '1'],
    '$_GET' => ['write' => '1'],
    '$_SERVER' => ['isset' => '1'],
    '$argc' => ['read' => '1'],
    '$argv' => ['read' => '1'],
    '$http_response_header' => ['read' => '1'],
], 'Predefined variable spellings retain their access context');

$expectedWrappers = [
    'data' => ['read' => '2-5'],
    'file' => ['read' => '2-5'],
    'php' => ['read' => '1', 'write' => '2-5'],
];
if (in_array('phar', $rules['symbols']['stream_wrappers'], true)) {
    $expectedWrappers['phar'] = ['reference' => '1'];
}
ksort($expectedWrappers);
check($symbols['stream_wrappers'] === $expectedWrappers,
    'Wrapper facts retain only the known scheme in a stream path context');

$expectedFilters = [
    'convert.base64-encode' => ['applied' => '2-5'],
    'dechunk' => ['applied' => '1'],
];
$hasZlib = in_array('zlib.inflate', $rules['public_selectors'], true);
$hasBzip2 = in_array('bzip2.compress', $rules['public_selectors'], true);
if ($hasZlib) {
    $expectedFilters['zlib.inflate'] = ['applied' => '1'];
}
if ($hasBzip2) {
    $expectedFilters['bzip2.compress'] = ['applied' => '2-5'];
    $expectedFilters['bzip2.decompress'] = ['applied' => '2-5'];
}
ksort($expectedFilters);
check($symbols['stream_filters'] === $expectedFilters
    && $rules['function_selectors'] === [
        'stream_filter_append' => ['filter_name' => $rules['public_selectors']],
        'stream_filter_prepend' => ['filter_name' => $rules['public_selectors']],
    ], 'Filter names match registered selectors and factory rules');

$append = $report['application']['functions']['stream_filter_append']['calls'];
$approved = [];
foreach ($append as $call) {
    $filter = $call['arguments'][1];
    $option = $call['arguments'][3];
    if (($filter['public_selector'] ?? null) === 'convert.base64-encode') {
        $approved[] = [$filter['public_selector'], $filter['form'], $option['types'][0], $option['expression']];
    }
}
sort($approved);
check($approved === [
    ['convert.base64-encode', 'named', 'object', 'operator'],
    ['convert.base64-encode', 'positional', 'array', 'array'],
], 'The filter selector and option type stay in the same call tuple');

$optionalFilters = [];
foreach ($report['application']['functions'] as $function => $facts) {
    if (!isset($rules['function_selectors'][$function])) {
        continue;
    }
    foreach ($facts['calls'] as $call) {
        $selector = $call['arguments'][1]['public_selector'] ?? null;
        if (in_array($selector, ['bzip2.compress', 'bzip2.decompress', 'zlib.inflate'], true)) {
            $optionalFilters[] = [$selector, $function, $call['arguments'][3]['types'][0]];
        }
    }
}
$expectedOptional = [];
if ($hasBzip2) {
    $expectedOptional = [
        ['bzip2.compress', 'stream_filter_append', 'object'],
        ['bzip2.compress', 'stream_filter_prepend', 'array'],
        ['bzip2.decompress', 'stream_filter_append', 'unknown'],
        ['bzip2.decompress', 'stream_filter_prepend', 'object'],
    ];
}
if ($hasZlib) {
    $expectedOptional[] = ['zlib.inflate', 'stream_filter_prepend', 'object'];
}
sort($optionalFilters);
check($optionalFilters === $expectedOptional, 'Optional compression filters follow the compiled factory registry');

foreach ($symbols as $family => $used) {
    foreach (array_keys($used) as $name) {
        if (!in_array($name, $rules['symbols'][$family], true)) {
            throw new RuntimeException('Reported name missing from build rules');
        }
    }
}
check(!str_contains($json, 'Canary') && !file_exists($root . '/PrivateExecutionSentinelCanary'),
    'Only approved names are exported and source is inert');
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_additional_symbols_fixture';
foreach (glob($root . '/*') as $file) {
    unlink($file);
}
rmdir($root);
?>
--EXPECT--
Parsed fixture
Properties require a known public member and the correct access form
Predefined variable spellings retain their access context
Wrapper facts retain only the known scheme in a stream path context
Filter names match registered selectors and factory rules
The filter selector and option type stay in the same call tuple
Optional compression filters follow the compiled factory registry
Only approved names are exported and source is inert
