--TEST--
Census keeps private reflected member evidence with the call that uses it
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_reflected_members_fixture';
mkdir($root);
file_put_contents($root . '/PrivateSourceCanary.php', <<<'PHP'
<?php
namespace PrivateScopeCanary;

class TargetCanary {
    private const PRESENT_CANARY = 'PrivateValueCanary';
    public int $typedCanary;
    public static $staticCanary;
    public string $explicitCanary = 'PrivateDefaultCanary';
    public function __construct(public ?string $promotedCanary = 'PrivateParameterCanary') {}
}
class ChildCanary extends \PrivateScopeCanary\TargetCanary {}
class OtherCanary {}
class DuplicateCanary { private const PRESENT_CANARY = 1; }
class DuplicateCanary { private const DIFFERENT_CANARY = 2; }

(new \ReflectionClass(TargetCanary::class))->getConstant('PRESENT_CANARY');
(new \ReflectionClass(TargetCanary::class))->getConstant('MISSING_CANARY');
(new \ReflectionClass(\DateTime::class))->getConstant('ATOM');
(new \ReflectionClass(TargetCanary::class))->getReflectionConstant('MISSING_CANARY');
(new \ReflectionClass($unknown))->getConstant('PRESENT_CANARY');
(new \ReflectionClass(ChildCanary::class))->getConstant('PRESENT_CANARY');
(new \ReflectionClass(TargetCanary::class))->hasConstant('PRESENT_CANARY');
(new \ReflectionClass(DuplicateCanary::class))->hasConstant('PRESENT_CANARY');
$reflector = new \ReflectionClass(TargetCanary::class);
if ($reflector->hasConstant(name: 'PRESENT_CANARY')) {
    $result = $reflector->getConstant(name: 'PRESENT_CANARY');
}
$reflector = new \ReflectionClass(TargetCanary::class);
if (!$reflector->hasConstant('PRESENT_CANARY')) {
} else {
    $result = $reflector->getConstant(name: 'PRESENT_CANARY');
}
$reflector = new \ReflectionClass(TargetCanary::class);
if ($reflector->hasConstant('PRESENT_CANARY')) {
    $reflector->getConstant('MISSING_CANARY');
}
$reflector = new \ReflectionClass(TargetCanary::class);
if ($reflector->hasConstant('PRESENT_CANARY')) {
    $reflector = $unknown;
    $reflector->getConstant('PRESENT_CANARY');
}

(new \ReflectionProperty(TargetCanary::class, 'typedCanary'))->setValue(new TargetCanary, 1);
(new \ReflectionProperty(TargetCanary::class, 'typedCanary'))->setValue(new ChildCanary, 2);
(new \ReflectionProperty(TargetCanary::class, 'typedCanary'))->setValue(new OtherCanary, 3);
(new \ReflectionProperty(TargetCanary::class, 'typedCanary'))->setValue($unknown, 4);
(new \ReflectionProperty(TargetCanary::class, 'typedCanary'))->setRawValue(new TargetCanary, 1);
(new \ReflectionProperty(TargetCanary::class, 'staticCanary'))->setValue('PrivateValueCanary');
(new \ReflectionProperty(TargetCanary::class, 'promotedCanary'))->hasDefaultValue();
(new \ReflectionProperty(TargetCanary::class, 'explicitCanary'))->getDefaultValue();
(new \ReflectionProperty(TargetCanary::class, 'missingCanary'))->getDefaultValue();
(new \ReflectionProperty(ChildCanary::class, 'typedCanary'))->getDefaultValue();
(new \ReflectionProperty(\Attribute::class, 'flags'))->setValue(new \Attribute, 1);
$property = new \ReflectionProperty(TargetCanary::class, 'typedCanary');
$property->setRawValue(new ChildCanary, 5);
PHP);

$child = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
$stdout = stream_get_contents($pipes[1]);
$stderr = stream_get_contents($pipes[2]);
fclose($pipes[1]);
fclose($pipes[2]);
var_dump(proc_close($child), $stderr, stripos($stdout, 'canary') === false);
$report = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
var_dump($report['coverage']['application']['files_failed'], $report['application']['guards']['member_exists']);
$rows = [];
foreach ($report['application']['methods'] as $name => $entry) {
    foreach ($entry['calls'] as $call) {
        $member = $call['relations'][0] ?? null;
        if ($member === null) {
            continue;
        }
        $values = [$member['member_exists'], $member['member_static'], $member['object_relation'],
                   $member['default_value'], $call['count']];
        $rows[] = $name . ' ' . json_encode($values) . (isset($call['guard']) ? ' ' . $call['guard'] : '');
    }
}
sort($rows, SORT_STRING);
echo implode("\n", $rows), "\n";
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_reflected_members_fixture';
unlink($root . '/PrivateSourceCanary.php');
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(true)
string(1) "0"
string(3) "2-5"
ReflectionClass::getConstant [false,true,"unknown","unknown","2-5"]
ReflectionClass::getConstant [null,true,"unknown","unknown","2-5"]
ReflectionClass::getConstant [true,true,"unknown","unknown","2-5"]
ReflectionClass::getConstant [true,true,"unknown","unknown","2-5"] member_exists
ReflectionClass::getReflectionConstant [false,true,"unknown","unknown","1"]
ReflectionClass::hasConstant [null,true,"unknown","unknown","1"]
ReflectionClass::hasConstant [true,true,"unknown","unknown","1"]
ReflectionProperty::getDefaultValue [false,null,"unknown","unknown","1"]
ReflectionProperty::getDefaultValue [null,null,"unknown","unknown","1"]
ReflectionProperty::getDefaultValue [true,false,"unknown","explicit","1"]
ReflectionProperty::hasDefaultValue [true,false,"unknown","absent","1"]
ReflectionProperty::setRawValue [true,false,"same_class","absent","1"]
ReflectionProperty::setRawValue [true,false,"subclass","absent","1"]
ReflectionProperty::setValue [true,false,"same_class","absent","2-5"]
ReflectionProperty::setValue [true,false,"subclass","absent","1"]
ReflectionProperty::setValue [true,false,"unknown","absent","1"]
ReflectionProperty::setValue [true,false,"unrelated_class","absent","1"]
ReflectionProperty::setValue [true,true,"unknown","implicit_null","1"]
