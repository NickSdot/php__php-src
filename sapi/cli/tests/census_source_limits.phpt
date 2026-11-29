--TEST--
Census skips unreadable files, symlinks, and files past its parser budget
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows' || !function_exists('posix_geteuid') || posix_geteuid() === 0) {
    die('skip requires an unprivileged POSIX user');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_source_limits_fixture';
$source = $root . '/scan';
mkdir($root);
mkdir($source);
file_put_contents($root . '/external.php', '<?php $value = (integer) 1;');
symlink($root . '/external.php', $source . '/file-link.php');
symlink($root, $source . '/directory-link');
file_put_contents($source . '/private.php', '<?php $value = (integer) 1;');
chmod($source . '/private.php', 0000);
file_put_contents($source . '/oversize.php', '<?php $value = (integer) 1;' . str_repeat('$a = 0;', 3000));
file_put_contents($source . '/valid.php', '<?php $value = (int) 1;');

$process = proc_open([PHP_BINARY, '--census', 'export', $source], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
$report = json_decode(stream_get_contents($pipes[1]), true, flags: JSON_THROW_ON_ERROR);
var_dump(stream_get_contents($pipes[2]));
fclose($pipes[1]);
fclose($pipes[2]);
var_dump(proc_close($process));

$coverage = $report['coverage']['application'];
var_dump($coverage['files_parsed'], $coverage['files_failed'], $coverage['files_skipped'], $coverage['complete']);
var_dump($report['application']['syntax']['(int)'], $report['application']['syntax']['(integer)']);
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_source_limits_fixture';
foreach (glob($root . '/scan/*') as $file) {
    unlink($file);
}
rmdir($root . '/scan');
unlink($root . '/external.php');
rmdir($root);
?>
--EXPECT--
string(0) ""
int(0)
string(1) "1"
string(1) "0"
string(3) "2-5"
bool(false)
string(1) "1"
string(1) "0"
