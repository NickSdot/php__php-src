--TEST--
Census retains approved candidate words with separate contexts and case matches
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$root = __DIR__ . '/census_keyword_candidates_fixture';
mkdir($root);
file_put_contents($root . '/source.php', <<<'PHP'
<?php
namespace PrivateNamespaceCanary\in\OUT {
    class let {
        const namespace = 1, NAMESPACE = 2;
        public $namespace = '';
        public function namespace() {}
        public function rEaDoNlY() {}
    }
    interface OUT {
        const namespace = 1;
    }
    trait in {
        const NAMESPACE = 2;
    }
    enum InOut {
        const _ = 1;
        const namespace = 2;
        case IN;
    }
    function Is() {}
    const _ = 1, OUT = 2;

    \class_alias(\stdClass::class, 'PrivateAliasNameCanary\\Is');
    \class_alias(\stdClass::class, 'PrivateAliasNameCanary\\let');
    \class_alias(\stdClass::class, 'PrivateAliasNameCanary\\in');
    \class_alias(\stdClass::class, 'PrivateAliasNameCanary\\inout');
    \class_alias(\stdClass::class, 'PrivateAliasNameCanary\\_');
    \class_alias(alias: __NAMESPACE__ . '\\out', class: \stdClass::class);
    \class_alias(\stdClass::class, $unknown);
    class_alias(\stdClass::class, 'let');
    \class_alias(\stdClass::class, "PrivateInvalidAliasCanary/\\let");
    $path = __NAMESPACE__ . '\\PrivateSuffixCanary';
    $notQualified = __NAMESPACE__ . 'out';
    // class readonly {} const namespace = 4;
    $unrelated = 'let is readonly';
    let::NAMESPACE;
    new class {};
}
namespace PrivateImportsCanary {
    use PrivatePrefixCanary\{let, const PrivateConstantCanary as inout, function PrivateFunctionCanary as IS};
    use PrivatePrefixCanary\PrivateTargetCanary as _;
    use const PrivatePrefixCanary\IN;
    use function PrivatePrefixCanary\readonly;
}
namespace PrivateDeclarationsCanary {
    class _ {}
    function _() {}
    function readonly() {}
}
PHP);
file_put_contents($root . '/parse_failure.php', '<?php class let {} function (');

function runCensus(string ...$args): string {
    $process = proc_open([PHP_BINARY, '--census', ...$args], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $out = stream_get_contents($pipes[1]);
    $err = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    if (proc_close($process) !== 0 || $err !== '') {
        throw new RuntimeException($err);
    }
    return $out;
}

$rules = json_decode(runCensus('--build-rules'), true, flags: JSON_THROW_ON_ERROR);
$json = runCensus('export', $root);
$report = json_decode($json, true, flags: JSON_THROW_ON_ERROR);
$matches = $report['application']['keyword_matches'];
$expected = [
    'let' => ['class_alias' => '1', 'class_declaration' => '1', 'class_import_alias' => '1'],
    'is' => [
        'class_alias_case_variant' => '1',
        'function_declaration_case_variant' => '1',
        'function_import_alias_case_variant' => '1',
    ],
    'in' => [
        'class_alias' => '1',
        'enum_case_declaration_case_variant' => '1',
        'constant_import_alias_case_variant' => '1',
        'namespace_component' => '1',
        'trait_declaration' => '1',
    ],
    'out' => [
        'class_alias' => '1',
        'constant_declaration_case_variant' => '1',
        'interface_declaration_case_variant' => '1',
        'namespace_component_case_variant' => '1',
    ],
    'inout' => ['class_alias' => '1', 'constant_import_alias' => '1', 'enum_declaration_case_variant' => '1'],
    'namespace' => [
        'class_constant_exact' => '1',
        'class_constant_case_variant' => '1',
        'interface_constant_exact' => '1',
        'trait_constant_case_variant' => '1',
        'enum_constant_exact' => '1',
        'method_declaration' => '1',
    ],
    'readonly' => ['function_declaration' => '1', 'function_import_alias' => '1', 'method_declaration_case_variant' => '1'],
    '_' => [
        'class_alias' => '1',
        'enum_constant_exact' => '1',
        'class_declaration' => '1',
        'class_import_alias' => '1',
        'constant_declaration' => '1',
        'function_declaration' => '1',
    ],
];
if ($matches !== $expected) {
    var_export($matches);
    throw new RuntimeException('Candidate facts or contexts differ');
}
echo "Eight candidates retain their context and case match\n";

foreach ($matches as $word => $contexts) {
    if (!in_array($word, $rules['keyword_candidates'], true)
            || array_diff(array_keys($contexts), $rules['keyword_contexts'])) {
        throw new RuntimeException('A candidate or context is outside the build rules');
    }
}
echo "Every emitted candidate and context is in the generated rules\n";
var_dump($report['application']['syntax']['namespace_string_concat']);
var_dump($report['coverage']['application']['files_parsed']);
var_dump($report['coverage']['application']['files_failed']);
var_dump(str_contains($json, 'Canary'));
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_keyword_candidates_fixture';
foreach (glob($root . '/*') as $file) {
    unlink($file);
}
rmdir($root);
?>
--EXPECT--
Eight candidates retain their context and case match
Every emitted candidate and context is in the generated rules
string(3) "2-5"
string(1) "1"
string(1) "1"
bool(false)
