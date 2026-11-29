--TEST--
Census distinguishes configured, Composer-required, and source-referenced extensions
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_extension_provenance_fixture';
mkdir($root);
mkdir($root . '/vendor');
file_put_contents($root . '/php.ini', <<<'INI'
extension = "../PrivateDirectoryCanary/php_curl.DLL"
extension = curl
extension = "https://PrivateDomainCanary/zlib.so"
extension = "${PRIVATE_INI_CANARY}"
extension = "PrivateModuleCanary.so"
zend_extension = "/PrivateDirectoryCanary/opcache.so"
[HOST=private.invalid]
extension = intl
INI);
file_put_contents($root . '/composer.json', <<<'JSON'
{"require":{"ext-zip":"*","ext-private-canary":"*","ext-openssl":false},"require-dev":{"ext-mbstring":"*"},"suggest":{"ext-intl":"optional"},"config":{"platform":{"ext-dom":"1.2"}}}
JSON);
file_put_contents($root . '/composer.lock', <<<'JSON'
{"packages":[{"require":{"ext-ldap":"1.*"}}],"packages-dev":[{"require":{"ext-pgsql":"*"}}],"platform":{"ext-zend-opcache":"*"}}
JSON);
file_put_contents($root . '/source.php', <<<'PHP'
<?php
namespace PrivateNamespaceCanary;
use function json_encode as PrivateAliasCanary;
PrivateAliasCanary([]);
\DateTime::class;
\extension_loaded('bz2');
\extension_loaded('PrivateProbeCanary');
function extension_loaded($name) {}
extension_loaded('snmp');
PHP);
file_put_contents($root . '/vendor/constant.php', '<?php FILTER_VALIDATE_INT;');
file_put_contents($root . '/broken.php', '<?php \extension_loaded("session"); function (');

function scan_extensions(string $root): array {
    $process = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $json = stream_get_contents($pipes[1]);
    $errors = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    var_dump(proc_close($process), $errors, stripos($json, 'canary') === false);
    return json_decode($json, true, flags: JSON_THROW_ON_ERROR);
}

$report = scan_extensions($root);
$extensions = $report['environment']['extensions'];
echo json_encode($extensions['configured']), "\n";
echo json_encode($extensions['required']), "\n";
echo json_encode(array_values(array_diff($extensions['referenced'], ['Core', 'standard']))), "\n";
echo json_encode($extensions['loaded']), "\n";
var_dump($report['environment']['unrecognized_ini_count'], $report['coverage']['application']['files_failed']);

file_put_contents($root . '/php.ini', "extension = json\n[BrokenCanary\n");
file_put_contents($root . '/composer.json', '{}');
unlink($root . '/composer.lock');
unlink($root . '/source.php');
unlink($root . '/vendor/constant.php');
$extensions = scan_extensions($root)['environment']['extensions'];
echo json_encode([$extensions['configured'], $extensions['required'], $extensions['referenced']]), "\n";
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_extension_provenance_fixture';
foreach (['php.ini', 'composer.json', 'composer.lock', 'source.php', 'broken.php', 'vendor/constant.php'] as $file) {
    if (is_file($root . '/' . $file)) {
        unlink($root . '/' . $file);
    }
}
rmdir($root . '/vendor');
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(true)
["Zend OPcache","curl"]
["Zend OPcache","ldap","mbstring","pgsql","zip"]
["bz2","date","filter","json"]
null
string(3) "2-5"
string(1) "1"
int(0)
string(0) ""
bool(true)
[null,[],null]
