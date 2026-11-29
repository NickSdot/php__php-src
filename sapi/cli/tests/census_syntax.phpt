--TEST--
Census preserves syntax spellings, lexical scope, and grouped declaration sizes
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_syntax_fixture';
mkdir($root);
file_put_contents($root . '/shapes.php', <<<'PHP'
<?php
declare(strict_types=1);
namespace PrivateNamespaceCanary;
use Foo\{PrivateClassCanary, function privateImportedCanary, const PrivateConstantCanary};

$casts = (BOOL) ( boolean ) ( float ) (Double) (string) (bINaRY) (integer) (int) 1;
$noise = '(integer) (binary) return; new class';
$literalBackticks = '`PrivateBacktickLiteralCanary`';
$backtickExpression = `echo $value`;
$shellFunction = \shell_exec('PrivateShellFunctionCanary');
// (BOOLEAN) (DOUBLE) (BINARY)
$value = new \stdClass;
$value = new \stdClass();
$value = new class {};
$value = new class() {};
switch ($value) {
    case 1; break;
    case 2: break;
    default; break;
}
switch ($value) {
    default: break;
}
list([$a]) = $value;
foreach (array([1]) as list($a)) {}
foreach ($value as [$a]) {}

function &privateFunctionCanary(&$ref): \Fiber {
    $a =& $ref;
    try {
        privateCallCanary();
    } finally {
        $f = function () {
            return 1;
        };
        $f = fn () => 1;
        return $a;
    }
}
class PrivateDeclarationCanary {
    #[PrivateAttributeCanary]
    public string $first, $second;
    #[PrivateAttributeCanary]
    public const A = 1, B = 2;
    public string $hook { get => 'private'; }
    public function __construct(public int $promoted) {}
}
$caller(...$args);
$f = \strlen(...);
$value?->privateMethodCanary(namedArgument: 1);
$n = __NAMESPACE__;
PHP);
file_put_contents($root . '/weak.php', '<?php declare(strict_types=0);');
file_put_contents($root . '/missing.php', '<?php exit;');
file_put_contents($root . '/invalid.php', '<?php $value = (integer) 3; function privateParseCanary(');

$process = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
$stdout = stream_get_contents($pipes[1]);
$stderr = stream_get_contents($pipes[2]);
fclose($pipes[1]);
fclose($pipes[2]);
var_dump(proc_close($process), $stderr, stripos($stdout, 'canary') === false);
$report = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
var_dump($report['coverage']['application']['files_failed']);
$facts = $report['application']['syntax'];
foreach ([
    '(int)', '(integer)', '(bool)', '(boolean)', '(float)', '(double)', '(string)', '(binary)',
    'declare(strict_types=1)', 'declare(strict_types=0)', 'declare(strict_types omitted)',
    'namespace', 'use_class', 'use_function', 'use_const', 'short_array', 'array()',
    'list()', 'short_destructuring', 'foreach_list()', 'foreach_short_destructuring',
    'new_without_parentheses', 'new_with_parentheses', 'anonymous_class',
    'case:', 'case;', 'default:', 'default;', 'backticks', 'try', 'finally', 'return_in_finally',
    'closure', 'arrow_function', 'reference_assignment', 'reference_parameter', 'reference_return',
    'named_argument', 'argument_unpack', 'first_class_callable', 'dynamic_function_call',
    'attribute', 'attribute_grouped_property', 'attribute_grouped_constant', 'property_hook',
    'constructor_promotion', 'fiber_type_reference', 'nullsafe_access', '__NAMESPACE__',
] as $name) {
    echo $name, ' ', $facts[$name], "\n";
}
foreach ($report['application']['grouped_attributes'] as $row) {
    echo $row['target'], ' ', $row['declarations'], ' ', $row['count'], "\n";
}
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_syntax_fixture';
foreach (glob($root . '/*') as $file) {
    unlink($file);
}
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(true)
string(1) "1"
(int) 1
(integer) 1
(bool) 1
(boolean) 1
(float) 1
(double) 1
(string) 1
(binary) 1
declare(strict_types=1) 1
declare(strict_types=0) 1
declare(strict_types omitted) 1
namespace 1
use_class 1
use_function 1
use_const 1
short_array 1
array() 1
list() 1
short_destructuring 1
foreach_list() 1
foreach_short_destructuring 1
new_without_parentheses 2-5
new_with_parentheses 2-5
anonymous_class 2-5
case: 1
case; 1
default: 1
default; 1
backticks 1
try 1
finally 1
return_in_finally 1
closure 1
arrow_function 1
reference_assignment 1
reference_parameter 1
reference_return 1
named_argument 1
argument_unpack 1
first_class_callable 1
dynamic_function_call 1
attribute 2-5
attribute_grouped_property 1
attribute_grouped_constant 1
property_hook 1
constructor_promotion 1
fiber_type_reference 1
nullsafe_access 1
__NAMESPACE__ 1
property 2-5 1
class_constant 2-5 1
