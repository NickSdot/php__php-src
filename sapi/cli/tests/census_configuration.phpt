--TEST--
Census reports bounded INI declarations without applying project configuration
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_configuration_fixture';
mkdir($root);
file_put_contents($root . '/php.ini', <<<'INI'
memory_limit = 128m
display_errors = "stderr"
error_log = "/private/PathCanary/php.log"
auto_prepend_file = "/private/PathCanary/start.php"
register_argc_argv = "${CENSUS_ENV_CANARY}"
report_memleaks = off
zend_extension = "/private/PathCanary/extension.so"
private_ini_Canary = "PrivateValueCanary"

[PATH=/private/PathCanary]
memory_limit = 1G

[application]
max_execution_time = 60
INI);
putenv('CENSUS_ENV_CANARY=1');

function scanConfiguration(string $root): array {
    $process = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $stdout = stream_get_contents($pipes[1]);
    $stderr = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    var_dump(proc_close($process), $stderr, stripos($stdout, 'canary') === false);
    return json_decode($stdout, true, flags: JSON_THROW_ON_ERROR)['environment'];
}

$environment = scanConfiguration($root);
var_dump($environment['sapi']);
$ini = $environment['ini'];
foreach ($ini as $name => $entry) {
    echo $name, "\n";
    var_dump($entry['value']);
    if (!$entry['explicit'] || $entry['differs_from_default'] !== null || $entry['source'] !== 'configuration') {
        throw new RuntimeException('Unexpected provenance');
    }
}
var_dump($environment['unrecognized_ini_count']);

file_put_contents($root . '/php.ini', "register_argc_argv=on\n");
$environment = scanConfiguration($root);
var_dump($environment['ini']['register_argc_argv']['value']);

file_put_contents($root . '/php.ini', "memory_limit=128M\n[PrivateParseCanary\n");
$environment = scanConfiguration($root);
var_dump($environment['ini'], $environment['unrecognized_ini_count']);
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_configuration_fixture';
unlink($root . '/php.ini');
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(true)
string(3) "cli"
auto_prepend_file
string(10) "configured"
display_errors
string(6) "stderr"
error_log
string(4) "file"
max_execution_time
int(60)
memory_limit
string(4) "128M"
register_argc_argv
NULL
report_memleaks
bool(false)
string(3) "2-5"
int(0)
string(0) ""
bool(true)
bool(true)
int(0)
string(0) ""
bool(true)
NULL
NULL
