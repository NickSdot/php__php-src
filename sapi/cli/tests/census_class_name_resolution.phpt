--TEST--
Census resolves ::class operands from file-local class and namespace declarations
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_class_name_resolution_fixture';
mkdir($root);
file_put_contents($root . '/brackets.php', <<<'PHP'
<?php
namespace PrivateCanary\Client {
    use PrivateCanary\Library as Prefix;
    use PrivateCanary\Library\Subject as Alias;
    use PrivateCanary\Library\Both as Dual;
    use PrivateCanary\Library\Space as ImportedNamespace;

    Alias::class;
    Dual::class;
    ImportedNamespace::class;
    Prefix\sUbJeCt::class;
    Prefix\Both::class;
    Prefix\Space::class;
    \PrivateCanary::class;
    \DateTime::class;
    \PrivateCanary\Library\Conditional::class;
    \ElsewhereCanary\SeparateClass::class;
    namespace\local::class;
    namespace\Missing::class;
    $object::class;
    class Local {}
}
namespace PrivateCanary\Library {
    class Subject {}
    class Both {}
    if (true) {
        class Conditional {}
    }
}
namespace PrivateCanary\Library\Both\Child {}
namespace PrivateCanary\Library\Space\Deep {}
PHP);
file_put_contents($root . '/semicolon.php', <<<'PHP'
<?php
namespace ElsewhereCanary;
SeparateClass::class;
class SeparateClass {}
PHP);

$process = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
$out = stream_get_contents($pipes[1]);
$err = stream_get_contents($pipes[2]);
fclose($pipes[1]);
fclose($pipes[2]);
var_dump(proc_close($process), $err, str_contains($out, 'Canary'));
$report = json_decode($out, true, flags: JSON_THROW_ON_ERROR);
foreach ($report['application']['class_name_resolution'] as $row) {
    echo implode(' ', [$row['operand'], $row['name_form'], $row['import_match'], $row['resolution'], $row['count']]), "\n";
}
var_dump($report['coverage']['application']['files_parsed'], $report['coverage']['application']['files_failed']);
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_class_name_resolution_fixture';
foreach (glob($root . '/*') as $file) {
    unlink($file);
}
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(false)
name unqualified none known_class 1
name unqualified class ambiguous 1
name unqualified class known_class 1
name unqualified class known_namespace_prefix 1
name qualified prefix ambiguous 1
name qualified prefix known_class 1
name qualified prefix known_namespace_prefix 1
name fully_qualified none ambiguous 2-5
name fully_qualified none known_class 1
name fully_qualified none known_namespace_prefix 1
name relative none ambiguous 1
name relative none known_class 1
object_expression not_applicable none unknown 1
string(3) "2-5"
string(1) "0"
