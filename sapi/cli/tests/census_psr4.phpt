--TEST--
Census checks PSR-4 correspondence without exporting class names, prefixes, or paths
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
function put_fixture(string $root, string $path, string $contents): void {
    $file = "$root/$path";
    if (!is_dir(dirname($file))) {
        mkdir(dirname($file), recursive: true);
    }
    file_put_contents($file, $contents);
}

function show_correspondence(string $root, string $label): void {
    $child = proc_open([PHP_BINARY, '--census', 'export', $root], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
    $stdout = stream_get_contents($pipes[1]);
    $stderr = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    if (proc_close($child) !== 0 || $stderr !== '' || stripos($stdout, 'canary') !== false) {
        echo "Unexpected Census output\n";
        return;
    }
    $report = json_decode($stdout, true, flags: JSON_THROW_ON_ERROR);
    echo $label, ': ', json_encode($report['application']['architecture']['psr4']), "\n";
    if ($report['other_dependencies'] !== null) {
        echo 'dependencies: ', json_encode($report['other_dependencies']['architecture']['psr4']), "\n";
    }
}

$root = __DIR__ . '/census_psr4_fixture';
$namespace = 'PrivatePrefixCanary';
$declaration = "<?php namespace $namespace; class ThingCanary {}";
$cases = [
    'overlapping' => [
        ['autoload' => ['psr-4' => ["$namespace\\" => ['firstCanary/', 'secondCanary/'], "$namespace\\Deep\\" => 'otherCanary/']]],
        [
            'secondCanary/Deep/ThingCanary.php' => "<?php namespace $namespace\\Deep; class ThingCanary {}",
            'otherCanary/OtherCanary.php' => "<?php namespace $namespace\\Deep; interface OtherCanary {}",
        ],
    ],
    'dev' => [
        ['autoload-dev' => ['psr-4' => ["$namespace\\" => 'testsCanary/']]],
        ['testsCanary/ThingCanary.php' => $declaration],
    ],
    'namespace_case' => [
        ['autoload' => ['psr-4' => [strtolower($namespace) . '\\' => 'srcCanary/']]],
        ['srcCanary/ThingCanary.php' => $declaration],
    ],
    'file_case' => [
        ['autoload' => ['psr-4' => ["$namespace\\" => 'srcCanary/']]],
        ['srcCanary/thingcanary.php' => $declaration],
    ],
    'wrong_directory' => [
        ['autoload' => ['psr-4' => ["$namespace\\" => 'srcCanary/']]],
        ['differentCanary/ThingCanary.php' => $declaration],
    ],
    'unmapped' => [
        ['autoload' => ['psr-4' => ['OtherCanary\\' => 'otherCanary/']]],
        ['otherCanary/ThingCanary.php' => $declaration],
    ],
    'root_fallback' => [
        ['autoload' => ['psr-4' => ['' => './']]],
        ["$namespace/ThingCanary.php" => $declaration],
    ],
    'outside' => [
        ['autoload' => ['psr-4' => ["$namespace\\" => '../outsideCanary/']]],
        ['ThingCanary.php' => $declaration],
    ],
    'partially_known' => [
        ['autoload' => ['psr-4' => ["$namespace\\" => ['../outsideCanary/', 'srcCanary/']]]],
        ['srcCanary/ThingCanary.php' => $declaration],
    ],
];
foreach ($cases as $label => [$manifest, $files]) {
    $target = "$root/$label";
    put_fixture($target, 'composer.json', json_encode($manifest));
    foreach ($files as $path => $contents) {
        put_fixture($target, $path, $contents);
    }
    show_correspondence($target, $label);
}

$target = "$root/dependency";
put_fixture($target, 'composer.json', json_encode([
    'config' => ['vendor-dir' => 'supportCanary/vendorCanary'],
    'autoload' => ['psr-4' => ["$namespace\\" => 'srcCanary/']],
]));
put_fixture($target, 'supportCanary/vendorCanary/composer/installed.json', json_encode([
    'packages' => [[
        'name' => 'private-canary/package', 'version' => '1.0.0',
        'install-path' => '../../../dependencyCanary',
        'autoload' => ['psr-4' => ['DependencyPrefixCanary\\' => 'libCanary/']],
    ]],
]));
put_fixture($target, 'dependencyCanary/libCanary/TraitCanary.php', '<?php namespace DependencyPrefixCanary; trait TraitCanary {}');
put_fixture($target, 'supportCanary/vendorCanary/orphanCanary.php', '<?php class OrphanCanary {}');
put_fixture($target, 'srcCanary/ThingCanary.php', $declaration);
show_correspondence($target, 'application');
?>
--CLEAN--
<?php
$root = __DIR__ . '/census_psr4_fixture';
$files = new RecursiveIteratorIterator(new RecursiveDirectoryIterator($root, FilesystemIterator::SKIP_DOTS), RecursiveIteratorIterator::CHILD_FIRST);
foreach ($files as $file) {
    if ($file->isDir()) {
        rmdir($file->getPathname());
    } else {
        unlink($file->getPathname());
    }
}
rmdir($root);
?>
--EXPECT--
overlapping: {"compliant":"2-5","noncompliant":"0","not_mapped":"0","unresolved":"0"}
dev: {"compliant":"1","noncompliant":"0","not_mapped":"0","unresolved":"0"}
namespace_case: {"compliant":"0","noncompliant":"1","not_mapped":"0","unresolved":"0"}
file_case: {"compliant":"0","noncompliant":"1","not_mapped":"0","unresolved":"0"}
wrong_directory: {"compliant":"0","noncompliant":"1","not_mapped":"0","unresolved":"0"}
unmapped: {"compliant":"0","noncompliant":"0","not_mapped":"1","unresolved":"0"}
root_fallback: {"compliant":"1","noncompliant":"0","not_mapped":"0","unresolved":"0"}
outside: {"compliant":"0","noncompliant":"0","not_mapped":"0","unresolved":"1"}
partially_known: {"compliant":"1","noncompliant":"0","not_mapped":"0","unresolved":"0"}
application: {"compliant":"1","noncompliant":"0","not_mapped":"0","unresolved":"0"}
dependencies: {"compliant":"1","noncompliant":"0","not_mapped":"0","unresolved":"1"}
