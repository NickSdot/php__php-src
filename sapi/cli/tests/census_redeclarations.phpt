--TEST--
Census compares private constant names locally and reports only declaration pairs and source paths
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_redeclarations_fixture';
mkdir($root);
file_put_contents($root . '/source.php', <<<'PHP'
<?php
namespace PrivateCanary\Area;
const SAME = 1;
\define('PRIVATECANARY\\AREA\\SAME', 2);
const PrivateDuplicateCanary = 1, PrivateDuplicateCanary = 2;
const PrivateCrossFileCanary = 1;
\define('PrivateCaseCanary', 1);
\define('privatecaseCanary', 2);

if ($PrivatePredicateCanary) {
    if ($nested) {
        \define('PrivateExclusiveCanary', 1);
    }
} else {
    \define('PrivateExclusiveCanary', 2);
}
for ($i = 0; $i < 2; ++$i) {
    if ($i) {
        \define('PrivateInLoopCanary', 1);
    } else {
        \define('PrivateInLoopCanary', 2);
    }
}
function armOne() { \define('PrivateSeparateScopeCanary', 1); }
function armTwo() { \define('PrivateSeparateScopeCanary', 2); }
class PrivateClassCanary {
    const PrivateMemberCanary = 1;
    const PrivateMemberCanary = 2;
}
class PrivateOtherClassCanary {
    const PrivateMemberCanary = 3;
}
if ($PrivateConditionCanary) {
    class PrivateConditionalClassCanary { const PrivateCaseCanary = 1; }
} else {
    class pRIVATEcONDITIONALcLASSCanary { const PrivateCaseCanary = 2; }
}
\define($PrivateDynamicCanary, 1);
\define('PrivateUnprovedCanary', 2);
define('PrivateUnprovedCanary', 3);
PHP);
file_put_contents($root . '/elsewhere.php', '<?php namespace PrivateCanary\Area; const PrivateCrossFileCanary = 9;');

function scan(string $root): void {
    $child = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $out = stream_get_contents($pipes[1]);
    $err = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    if (proc_close($child) !== 0 || $err !== '' || stripos($out, 'canary') !== false) {
        throw new RuntimeException('Census failed or exported a private name');
    }
    $report = json_decode($out, true, flags: JSON_THROW_ON_ERROR);
    echo "Parse failures ", $report['coverage']['application']['files_failed'], "\n";
    foreach ($report['application']['constant_redeclarations'] as $row) {
        echo implode(' ', [...$row['declarations'], $row['overlap'], $row['count']]), "\n";
    }
}

scan($root);
file_put_contents($root . '/source.php', <<<'PHP'
<?php
goto PrivateLabelCanary;
if ($condition) {
    \define('PrivateJumpCanary', 1);
} else {
    PrivateLabelCanary:
    \define('PrivateJumpCanary', 2);
}
PHP);
scan($root);
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_redeclarations_fixture';
unlink($root . '/source.php');
unlink($root . '/elsewhere.php');
rmdir($root);
?>
--EXPECT--
Parse failures 0
global_constant global_constant same_path 1
global_constant define_call same_path 1
class_constant class_constant same_path 1
class_constant class_constant exclusive_paths 1
define_call define_call unknown 2-5
define_call define_call exclusive_paths 1
Parse failures 0
define_call define_call unknown 1
