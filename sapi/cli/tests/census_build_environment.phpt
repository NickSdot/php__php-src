--TEST--
Census reports public build capabilities without observing production runtime configuration
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
function run_cli(array $arguments): array {
    $process = proc_open([PHP_BINARY, ...$arguments], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $stdout = stream_get_contents($pipes[1]);
    $stderr = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    if (proc_close($process) !== 0 || $stderr !== '') {
        throw new RuntimeException($stderr);
    }
    return json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
}

$code = <<<'PHP'
$modules = array_values(array_diff(get_loaded_extensions(), ['zend_test', 'dl_test']));
sort($modules, SORT_STRING);
$drivers = class_exists('PDO', false) ? PDO::getAvailableDrivers() : null;
if ($drivers !== null) {
    $public = ['mysql', 'odbc', 'pgsql', 'sqlite', 'sqlsrv'];
    $drivers = array_values(array_unique(array_map(fn($name) => in_array($name, $public, true) ? $name : 'other', $drivers)));
    sort($drivers, SORT_STRING);
}
ob_start();
phpinfo(INFO_MODULES);
$info = ob_get_clean();
preg_match('/^ODBC library => (unixODBC|iODBC)$/m', $info, $odbc);
preg_match('/^Vendor Name => (OpenLDAP)$/m', $info, $ldap);
echo json_encode([$modules, $drivers, $odbc[1] ?? null, $ldap[1] ?? null]);
PHP;
[$modules, $drivers, $odbc, $ldap] = run_cli(['-n', '-r', $code]);
$root = __DIR__ . '/census_build_environment_fixture';
mkdir($root);
$environment = run_cli(['--census', 'export', $root])['environment'];
$rules = run_cli(['--census', '--build-rules'])['report_vocabulary']['environment'];
$extensions = $environment['extensions'];
$build = $environment['build'];
var_dump($environment === $rules, $extensions['compiled_in'] === $modules);
$reportedDrivers = $extensions['pdo_drivers'];
if ($reportedDrivers !== null) {
    sort($reportedDrivers, SORT_STRING);
}
var_dump($reportedDrivers === $drivers);
var_dump($odbc === null || ($build['odbc_provider'] === $odbc && $build['odbc_link_mode'] === 'manager'));
var_dump($ldap === null || $build['ldap_provider'] === $ldap);
var_dump($extensions['loaded'], $build['odbc_library_version']);
?>
--CLEAN--
<?php
rmdir(__DIR__ . '/census_build_environment_fixture');
?>
--EXPECT--
bool(true)
bool(true)
bool(true)
bool(true)
bool(true)
NULL
NULL
