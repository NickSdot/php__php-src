--TEST--
Census discovers bounded Composer dependency roots without executing or exporting private metadata
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_composer_fixture';
$outside = $root . '.outside';
$vendor = $root . '/deps/thirdparty';
mkdir($vendor . '/composer', 0777, true);
mkdir($vendor . '/psr/log', 0777, true);
mkdir($vendor . '/private-canary/package', 0777, true);
mkdir($root . '/plugins/PrivateAddonCanary', 0777, true);
mkdir($root . '/vendor');
mkdir($outside);
file_put_contents($outside . '/Source.php', '<?php round(1.1);');
symlink($outside, $vendor . '/PrivateLinkCanary');
file_put_contents($root . '/composer.json', json_encode([
    'name' => 'private-canary/root',
    'config' => ['vendor-dir' => 'deps/./thirdparty'],
    'autoload' => ['psr-4' => ['PrivateNamespaceCanary\\' => 'src']],
    'autoload-dev' => ['files' => ['PrivatePathCanary.php']],
    'scripts' => ['post-install-cmd' => ['@php PrivateScriptCanary.php']],
], JSON_THROW_ON_ERROR));
$locked = ['name' => 'psr/log', 'version' => '3.0.2'];
file_put_contents($root . '/composer.lock', json_encode([
    'packages' => [$locked, ['name' => 'private-canary/package', 'version' => 'dev-private-canary']],
    'packages-dev' => [],
], JSON_THROW_ON_ERROR));
file_put_contents($vendor . '/composer/installed.json', json_encode(['packages' => [
    $locked + ['install-path' => '../psr/log'],
    ['name' => 'private-canary/package', 'version' => 'dev-private-canary', 'install-path' => '../private-canary/package'],
    ['name' => 'private-canary/addon', 'version' => '1.0.0', 'install-path' => '../../../plugins/PrivateAddonCanary'],
    ['name' => 'private-canary/outside', 'version' => '1.0.0', 'install-path' => '../../../../PrivateOutsideCanary'],
    ['name' => 'private-canary/link', 'version' => '1.0.0', 'install-path' => '../PrivateLinkCanary'],
    ['name' => 'private-canary/duplicate', 'version' => '1.0.0', 'install-path' => '../psr/log'],
]], JSON_THROW_ON_ERROR));
file_put_contents($vendor . '/psr/log/composer.json', '{"name":"psr/log"}');
file_put_contents($vendor . '/psr/log/Modified.php', '<?php strpos("PrivateLiteralCanary", "a");');
file_put_contents($vendor . '/private-canary/package/Source.php', '<?php array_reverse([]);');
file_put_contents($root . '/plugins/PrivateAddonCanary/Source.php', '<?php array_sum([]);');
file_put_contents($root . '/vendor/ordinary.php', '<?php strtolower("PrivateLiteralCanary");');
file_put_contents($root . '/index.php', '<?php strtoupper("PrivateLiteralCanary");');
file_put_contents($root . '/shared.php', '<?php substr("PrivateLiteralCanary", 0);');
link($root . '/shared.php', $vendor . '/private-canary/package/Duplicate.php');
file_put_contents($vendor . '/composer/installed.php',
    '<?php file_put_contents(' . var_export($root . '/executed', true) . ', "PrivateExecutionCanary");');

function runCensus(string $root): array {
    $process = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $output = stream_get_contents($pipes[1]);
    $errors = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    if (proc_close($process) !== 0 || $errors !== '' || stripos($output, 'canary') !== false) {
        throw new RuntimeException('Census emitted an error or private metadata');
    }
    return json_decode($output, true, flags: JSON_THROW_ON_ERROR);
}
$report = runCensus($root);
var_dump(file_exists($root . '/executed'));
echo json_encode($report['composer'], JSON_THROW_ON_ERROR | JSON_UNESCAPED_SLASHES), "\n";
echo implode(' ', array_keys($report['application']['functions'])), "\n";
echo implode(' ', array_keys($report['other_dependencies']['functions'])), "\n";
var_dump($report['coverage']['other_dependencies']['families']['functions']);
file_put_contents($vendor . '/psr/log/composer.json', '{"name":"private-canary/renamed"}');
$report = runCensus($root);
echo json_encode($report['composer']['packages'], JSON_THROW_ON_ERROR), "\n";
var_dump(isset($report['other_dependencies']['functions']['strpos']));
unlink($vendor . '/composer/installed.json');
$report = runCensus($root);
echo json_encode($report['composer']['packages'], JSON_THROW_ON_ERROR | JSON_UNESCAPED_SLASHES), "\n";
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_composer_fixture';
$entries = new RecursiveIteratorIterator(new RecursiveDirectoryIterator($root, FilesystemIterator::SKIP_DOTS),
    RecursiveIteratorIterator::CHILD_FIRST);
foreach ($entries as $entry) {
    if ($entry->isDir() && !$entry->isLink()) {
        rmdir($entry->getPathname());
    } else {
        unlink($entry->getPathname());
    }
}
rmdir($root);
unlink($root . '.outside/Source.php');
rmdir($root . '.outside');
?>
--EXPECT--
bool(false)
{"autoload":{"psr-4":true,"psr-0":false,"classmap":false,"files":true,"custom":null},"packages":[{"name":"psr/log","version":"3.0.2","content":"locally_measured"}],"unrecognized_package_count":"2-5"}
strtolower strtoupper substr
array_reverse array_sum file_put_contents strpos
string(7) "partial"
[]
bool(true)
[{"name":"psr/log","version":"3.0.2","content":"locked_only"}]
