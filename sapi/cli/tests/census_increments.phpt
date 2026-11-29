--TEST--
Census joins increment syntax with locally proven operand types and string categories
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_increments_fixture';
mkdir($root);
file_put_contents($root . '/source.php', <<<'PHP'
<?php
$privateNumericCanary = '001e2';
++$privateNumericCanary;
$privateNameCanary = 'PrivateStringCanary';
$result = $privateNameCanary++;
$numeric = ' 1.5 ';
$numeric--;
$empty = '';
--$empty;
$unknownString = (string) $value;
$unknownString++;
$number = 1;
$number--;
$stale = '123';
privateCallCanary();
$stale++;
$unknown++;
$box->field++;
$nested = '123';
$array = [$nested++];
$branch = '123';
if ($condition) {
    $branch--;
}
PHP);
file_put_contents($root . '/broken.php', '<?php $bad = "literal"; ++$bad; function (');

$child = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
$stdout = stream_get_contents($pipes[1]);
$stderr = stream_get_contents($pipes[2]);
fclose($pipes[1]);
fclose($pipes[2]);
var_dump(proc_close($child), $stderr, str_contains($stdout, 'Canary'));
$data = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
var_dump($data['coverage']['application']['files_failed'], $data['coverage']['application']['families']['increments']);
foreach ($data['application']['increments'] as $row) {
    echo implode(' ', [$row['operator'], $row['operand_types'][0], $row['traits'][0] ?? '-', $row['count']]), "\n";
}
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_increments_fixture';
unlink($root . '/source.php');
unlink($root . '/broken.php');
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(false)
string(1) "1"
string(7) "partial"
++ unknown - 2-5
++ string - 1
++ string numeric 1
++ string nonnumeric 1
-- unknown - 1
-- int - 1
-- string numeric 1
-- string nonnumeric 1
