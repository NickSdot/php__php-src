--TEST--
Census recognizes historical DOM and PDO members without requiring their registration
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
function census(array $arguments): array {
    $process = proc_open([PHP_BINARY, '--census', ...$arguments], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $stdout = stream_get_contents($pipes[1]);
    $stderr = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    if (proc_close($process) !== 0 || $stderr !== '' || stripos($stdout, 'canary') !== false) {
        throw new RuntimeException('Unexpected Census output');
    }
    return json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
}

$root = __DIR__ . '/census_method_catalogue_fixture';
mkdir($root);
$rules = census(['--build-rules']);
$methods = $rules['method_catalogue'];
$constants = $rules['constant_catalogue'];
echo count($methods), ' methods, ', count($constants), " constant pairs\n";
$source = "<?php\n";
foreach ($methods as $name => $rule) {
    if ($name === 'DOMImplementation::getFeature') {
        continue;
    }
    [$class, $method] = explode('::', $name);
    $arguments = array_filter($rules['methods'][$name], static fn($slot) => !$slot['optional']);
    $params = implode(', ', array_fill(0, count($arguments), 'null'));
    $dsn = $rule['driver'] . ':PrivateDsnCanary';
    $source .= '(new \\' . $class . '(' . var_export($dsn, true) . '))->' . $method . '(' . $params . ");\n";
}
foreach ($constants as $legacy => $rule) {
    $source .= "\\$legacy;\n\\" . $rule['replacement'] . ";\n";
}
$source .= <<<'PHP'
(new \DOMImplementation)->gEtFeAtUrE(version: 'PrivateVersionCanary', feature: 'PrivateFeatureCanary');
(new \DOMImplementation)->getFeature(...);
\is_callable([new \DOMImplementation, 'getFeature']);
(new \DOMImplementation)->PrivateMemberCanary();
(new \PDO(dsn: 'sqlite:PrivateWrongDsnCanary'))->pgsqlGetPid();
(new \PDO())->pgsqlGetPid($unknown);
\PDO::mysql_attr_use_buffered_query;
\Pdo\Sqlite::OPEN_FLAGS;
PHP;
file_put_contents($root . '/PrivateSourceCanary.php', $source);
file_put_contents($root . '/shadow.php', <<<'PHP'
<?php
namespace Pdo;
class Firebird { public const ATTR_DATE_FORMAT = 1; }
Firebird::ATTR_DATE_FORMAT;
PHP);

$report = census(['export', $root]);
$group = $report['application'];
$calls = $group['methods']['DOMImplementation::getFeature'];
$row = $calls['calls'][0];
echo json_encode([$row['receiver'], $row['resolution'], array_column($row['arguments'], 'parameter'),
                  array_column($row['arguments'], 'form'), $calls['other_uses']]), "\n";
$target = $group['methods']['PDO::pgsqlGetPid']['calls'][0];
echo json_encode([$target['count'], $target['resolution'], $methods['PDO::pgsqlGetPid']['replacement']]), "\n";

$seen = 0;
foreach ($methods as $name => $rule) {
    $row = $group['methods'][$name]['calls'][0] ?? [];
    if (($row['count'] ?? null) === '1'
        && array_column($row['arguments'], 'parameter') === array_column($rules['methods'][$name], 'name')
        && $row['resolution'] === ($rule['registered'] ? 'confirmed' : 'possible')) {
        $seen++;
    }
}
echo $seen, " method shapes match the catalogue\n";
$reads = $group['symbols']['class_constants'];
$seen = 0;
foreach ($constants as $legacy => $rule) {
    $seen += ($reads[$legacy]['read'] ?? null) === '1';
    $seen += ($reads[$rule['replacement']]['read'] ?? null) === '1';
}
echo $seen, " constant spellings occur exactly once\n";
var_dump(isset($reads['PDO::mysql_attr_use_buffered_query']), isset($reads['Pdo\Sqlite::OPEN_FLAGS']));
var_dump($report['coverage']['application']['files_failed']);
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_method_catalogue_fixture';
unlink($root . '/PrivateSourceCanary.php');
unlink($root . '/shadow.php');
rmdir($root);
?>
--EXPECT--
37 methods, 42 constant pairs
["DOMImplementation","possible",["feature","version"],["named","named"],{"first_class_callable":"1","string_callable":"1"}]
["1","possible","Pdo\\Pgsql::getPid"]
37 method shapes match the catalogue
84 constant spellings occur exactly once
bool(false)
bool(false)
string(1) "0"
