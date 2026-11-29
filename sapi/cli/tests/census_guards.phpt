--TEST--
Census correlates recognized guards with the public calls they qualify
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_guards_fixture';
mkdir($root);
file_put_contents($root . '/source.php', <<<'PHP'
<?php
namespace PrivateNamespaceCanary;
use function function_exists as hasFunction;
function function_exists($PrivateCanary) { return true; }

if (hasFunction(function: 'StRlEn')) {
    \strlen('x');
    \count([]);
    $callback = static function () { \strlen('x'); };
    if (!\function_exists('strlen')) {
        \strlen('x');
    }
}
if (!\function_exists('StRPoS')) {
    \strpos('ab', 'a');
} else {
    \strpos('ab', 'a');
}
if (\extension_loaded('DaTe')) {
    \date_create('today');
    \strlen('y');
}
if (\class_exists(\DateTime::class, false)) {
    (new \DateTime())->format('c');
}

if (\PHP_VERSION_ID >= 80400) {
    \str_starts_with('abc', 'a');
    if (hasFunction('str_contains')) {
        \str_contains('abc', 'a');
    }
} else {
    \str_ends_with('abc', 'c');
}
if (\version_compare(\PHP_VERSION, '8.5', '>=')) {
    \strlen('abc');
}
if (\version_compare(\PHP_VERSION, '8.5', 'PrivateOperatorCanary')) {
    \array_key_exists('x', []);
}
if (function_exists('array_key_exists')) {
    \array_key_exists('x', []);
}
if (\function_exists($PrivateDynamicCanary)) {
    \array_key_exists('x', []);
}
PHP);

function runCensus(string $root): array {
    $child = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $out = stream_get_contents($pipes[1]);
    $err = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    if (proc_close($child) !== 0 || $err !== '' || str_contains($out, 'Canary')) {
        throw new RuntimeException('Census failed or exported a private name');
    }
    return json_decode($out, true, flags: JSON_THROW_ON_ERROR)['application'];
}
function show(array $facts, string $family, string $target): void {
    $guards = array_map(static fn (array $call) => $call['guard'] ?? '-', $facts[$family][$target]['calls']);
    sort($guards);
    echo $target, ' ', implode(' ', $guards), "\n";
}

$facts = runCensus($root);
foreach ($facts['guards'] as $guard => $count) {
    echo $guard, ' ', $count, "\n";
}
foreach (['strlen', 'count', 'strpos', 'date_create', 'str_starts_with', 'str_contains', 'str_ends_with', 'array_key_exists'] as $target) {
    show($facts, 'functions', $target);
}
show($facts, 'methods', 'DateTime::format');

file_put_contents($root . '/source.php', <<<'PHP'
<?php
goto PrivateLabelCanary;
if (\function_exists('strlen')) {
    PrivateLabelCanary:
    \strlen('a');
}
PHP);
$facts = runCensus($root);
echo 'With goto ', $facts['guards']['function_exists'], "\n";
show($facts, 'functions', 'strlen');
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_guards_fixture';
unlink($root . '/source.php');
rmdir($root);
?>
--EXPECT--
php_version_check 2-5
function_exists 2-5
extension_loaded 1
class_exists 1
strlen - function_exists php_version_check
count -
strpos - function_exists
date_create extension_loaded
str_starts_with php_version_check
str_contains function_exists
str_ends_with php_version_check
array_key_exists -
DateTime::format class_exists
With goto 1
strlen -
