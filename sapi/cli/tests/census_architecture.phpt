--TEST--
Census aggregates declaration, type, and property shapes without exporting project names
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_architecture_fixture';
mkdir($root);
file_put_contents($root . '/PrivateFileCanary.php', <<<'PHP'
<?php
namespace PrivateNamespaceCanary {
    use JsonSerializable as PrivateAliasCanary;
    trait PrivateTraitCanary {}
    enum PrivateEnumCanary: int { case PrivateCaseCanary = 1; }
    readonly class PrivateReadonlyCanary { public float $privatePropertyCanary; }
    final class PrivateClassCanary extends \ArrayObject implements PrivateAliasCanary {
        use PrivateTraitCanary;
        final public const int PrivateConstantCanary = 1, PrivateOtherConstantCanary = 2;
        public array $privateArrayCanary = ['PrivateLiteralCanary'];
        protected static $privateImplicitCanary;
        private string $privateAbsentCanary;
        public string $privateHookCanary { get => 'PrivateLiteralCanary'; }
        public function __construct(public readonly int $privatePromotedCanary = 1) {}
        public function jsonSerialize(): mixed { return []; }
        public function __debugInfo(): array {
            $nested = static function () { return 123; };
            return [];
        }
        public function __wakeup(): void {}
        public function __serialize(): array {
            if (true) { return []; }
        }
        public function privateSignatureCanary(
            ?string $a, int|string $b, \Countable&\Iterator $c, (\Countable&\Iterator)|null $d,
            \DateTime $e, PrivateClassCanary $f, PrivateUnresolvedCanary $g,
        ): static { return $this; }
    }
}
namespace {
    function privateGlobalCanary() {}
}
PHP);
file_put_contents($root . '/same_namespace.php', "<?php\r\nnamespace PRIVATENAMESPACECANARY;\r");
file_put_contents($root . '/broken.php', '<?php namespace BrokenCanary; function (');

$child = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
$stdout = stream_get_contents($pipes[1]);
$stderr = stream_get_contents($pipes[2]);
fclose($pipes[1]);
fclose($pipes[2]);
var_dump(proc_close($child), $stderr, stripos($stdout, 'canary') !== false);
$report = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
$data = $report['application']['architecture'];
echo json_encode([$data['files'], $data['lines'], $data['namespaces'], $data['psr4']]), "\n";
echo json_encode([$report['coverage']['application']['files_failed'], $report['coverage']['application']['families']['architecture']]), "\n";
foreach ($data['declarations'] as $row) {
    if (in_array($row['kind'], ['class', 'enum'], true)) {
        echo json_encode($row), "\n";
    }
}
echo json_encode($data['types']), "\n";
foreach ($data['properties'] as $row) {
    echo json_encode($row), "\n";
}
foreach ($data['magic_method_bodies'] as $row) {
    echo json_encode($row), "\n";
}
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_architecture_fixture';
unlink($root . '/PrivateFileCanary.php');
unlink($root . '/same_namespace.php');
unlink($root . '/broken.php');
rmdir($root);
?>
--EXPECT--
int(0)
string(0) ""
bool(false)
["2-5","21-100",{"namespaced_files":"2-5","global_files":"1","distinct_namespaces":"1"},{"compliant":"0","noncompliant":"0","not_mapped":"0","unresolved":"2-5"}]
["1","partial"]
{"kind":"class","namespaced":true,"modifiers":["final"],"extends":"ArrayObject","implements":["JsonSerializable"],"inheritance_depth":"1","uses_traits":["unknown"],"magic_methods":["__construct","__wakeup","__serialize","__debugInfo"],"public_interface_methods":["JsonSerializable::jsonSerialize"],"count":"1"}
{"kind":"class","namespaced":true,"modifiers":["readonly"],"extends":null,"implements":[],"inheritance_depth":"0","uses_traits":[],"magic_methods":[],"public_interface_methods":[],"count":"1"}
{"kind":"enum","namespaced":true,"modifiers":["final"],"extends":null,"implements":[],"backing_type":"int","uses_traits":[],"magic_methods":[],"public_interface_methods":[],"count":"1"}
{"parameters":{"unknown":"1","int":"1","nullable":"1","union":"1","intersection":"1","dnf":"1","user_defined":"1","internal_class":"1"},"returns":{"array":"2-5","mixed":"1","void":"1","static":"1","untyped":"2-5"},"properties":{"int":"1","float":"1","string":"2-5","array":"1","untyped":"1"},"class_constants":{"int":"2-5"}}
{"type":"array","visibility":"public","static":false,"readonly":false,"default":"explicit_array","promoted":false,"hooks":[],"count":"1"}
{"type":"float","visibility":"public","static":false,"readonly":true,"default":"absent","promoted":false,"hooks":[],"count":"1"}
{"type":"int","visibility":"public","static":false,"readonly":true,"default":"absent","promoted":true,"hooks":[],"count":"1"}
{"type":"string","visibility":"private","static":false,"readonly":false,"default":"absent","promoted":false,"hooks":[],"count":"1"}
{"type":"string","visibility":"public","static":false,"readonly":false,"default":"unknown","promoted":false,"hooks":["get"],"count":"1"}
{"type":"untyped","visibility":"protected","static":true,"readonly":false,"default":"implicit_null","promoted":false,"hooks":[],"count":"1"}
{"method":"__construct","return_types":["null"],"fallthrough":true,"count":"1"}
{"method":"__debugInfo","return_types":["array"],"fallthrough":false,"count":"1"}
{"method":"__serialize","return_types":["array"],"fallthrough":null,"count":"1"}
{"method":"__wakeup","return_types":["null"],"fallthrough":true,"count":"1"}
