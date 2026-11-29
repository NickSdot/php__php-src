--TEST--
Census selects isolated startup before php.ini and OPcache preloading
--EXTENSIONS--
opcache
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
if (!function_exists('posix_geteuid')) {
    die('skip POSIX extension required for root preload configuration');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_preload_fixture';
mkdir($root);
mkdir($root . '/conf.d');
file_put_contents($root . '/app.php', '<?php echo "application";');
file_put_contents($root . '/preload.php', '<?php file_put_contents(__DIR__ . "/sentinel", "preloaded");');
file_put_contents($root . '/prepend.php', '<?php file_put_contents(__DIR__ . "/prepend-sentinel", "prepended");');
file_put_contents($root . '/php.ini', "auto_prepend_file=\"$root/prepend.php\"\n");
file_put_contents($root . '/conf.d/10-preload.ini',
    "opcache.enable_cli=1\nopcache.preload=\"$root/preload.php\"\n"
    . (posix_geteuid() === 0 ? "opcache.preload_user=root\n" : "")
);
putenv("PHP_INI_SCAN_DIR=$root/conf.d");
putenv("PHPRC=$root");

function runCensusChild(array $args): array {
    $process = proc_open([PHP_BINARY, ...$args], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $stdout = stream_get_contents($pipes[1]);
    $stderr = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    return [proc_close($process), $stdout, $stderr];
}

[$status, $stdout, $stderr] = runCensusChild(['--census', 'export', $root]);
var_dump($status, $stderr);
var_dump(json_decode($stdout, true, flags: JSON_THROW_ON_ERROR)['php_version'] === PHP_VERSION);
var_dump(file_exists($root . '/sentinel'));
var_dump(file_exists($root . '/prepend-sentinel'));
[$status, $stdout, $stderr] = runCensusChild([$root . '/app.php']);
var_dump($status, $stdout, $stderr);
var_dump(file_get_contents($root . '/sentinel'));
var_dump(file_get_contents($root . '/prepend-sentinel'));
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_preload_fixture';
unlink($root . '/conf.d/10-preload.ini');
rmdir($root . '/conf.d');
foreach (glob($root . '/*') as $file) {
    unlink($file);
}
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(true)
bool(false)
bool(false)
int(0)
string(11) "application"
string(0) ""
string(9) "preloaded"
string(9) "prepended"
