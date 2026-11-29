--TEST--
Census keeps monthly snapshots and consent for the stable logical deployment target
--SKIPIF--
<?php
if (PHP_OS_FAMILY === 'Windows') {
    die('skip Census CLI is not available on Windows');
}
?>
--FILE--
<?php
$fixture = __DIR__ . '/census_state_fixture';
$home = $fixture . '/home';
$releases = $fixture . '/releases';
$first = $releases . '/first';
$second = $releases . '/second';
$target = $fixture . '/current';
$environment = array_replace(getenv(), ['HOME' => $home, 'XDG_STATE_HOME' => '']);
mkdir($home, 0700, true);
mkdir($first, 0700, true);
mkdir($second, 0700, true);
file_put_contents($first . '/source.php', '<?php $x = (int) 1;');
file_put_contents($second . '/source.php', '<?php $x = (string) 1;');
symlink($first, $target);

function startCensus(string ...$args): array {
    global $environment, $fixture;
    $process = proc_open(
        [PHP_BINARY, '--census', ...$args],
        [1 => ['pipe', 'w'], 2 => ['pipe', 'w']],
        $pipes,
        $fixture,
        $environment,
    );
    return [$process, $pipes];
}

function finishCensus(array $child, int $expectedCode = 0): array {
    [$process, $pipes] = $child;
    $out = stream_get_contents($pipes[1]);
    $err = stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    $code = proc_close($process);
    if ($code !== $expectedCode) {
        throw new RuntimeException("Unexpected exit code $code: $err");
    }
    return [$out, $err];
}

function stateStatus(string $path): array {
    [$out, $err] = finishCensus(startCensus('status', $path));
    if ($err !== '') {
        throw new RuntimeException($err);
    }
    return json_decode($out, true, flags: JSON_THROW_ON_ERROR);
}

function snapshot(string $filename): array {
    return json_decode(file_get_contents($filename), true, flags: JSON_THROW_ON_ERROR);
}

function check(bool $value, string $label): void {
    if (!$value) {
        throw new RuntimeException($label);
    }
    echo $label, "\n";
}

$cache = $home . (PHP_OS_FAMILY === 'Darwin' ? '/Library/Application Support' : '/.local/state') . '/php-census';
$status = stateStatus('./current');
check($status['mode'] === 'local' && $status['last_local_period'] === null && !file_exists($cache),
    'Fresh status leaves state absent');
[$export, $err] = finishCensus(startCensus('export', $target));
check($err === '' && json_decode($export, true, flags: JSON_THROW_ON_ERROR)['dedup_id'] === null
    && !file_exists($cache), 'Explicit export leaves state absent');

$jobs = [startCensus($target), startCensus('./current//.')];
foreach ($jobs as $job) {
    check(finishCensus($job) === ['', ''], 'Concurrent due invocation succeeded');
}
$identities = glob($cache . '/*', GLOB_ONLYDIR);
$directory = $identities[0];
$slots = glob($directory . '/snapshot-*.json');
$token = file_get_contents($directory . '/token');
$report = snapshot($slots[0]);
$period = $report['period'];
check(count($identities) === 1 && count($slots) === 1 && strlen($token) === 32
    && $report['dedup_id'] === hash('sha256', "PHP Census deduplication id v1\0" . $token)
    && !str_contains(file_get_contents($slots[0]), bin2hex($token)),
    'Concurrent first runs published one token and one snapshot');
check((fileperms($cache) & 0777) === 0700 && (fileperms($directory) & 0777) === 0700
    && (fileperms($directory . '/token') & 0777) === 0600
    && (fileperms($slots[0]) & 0777) === 0600, 'Private permissions');

$status = stateStatus($target);
check($status['last_local_period'] === $period && $status['next_due_period'] > $period
    && $status['last_accepted_period'] === null && $status['coverage'] === $report['coverage'],
    'Status distinguishes local collection from accepted submission');

unlink($target);
finishCensus(startCensus($target));
check(count(glob($directory . '/snapshot-*.json')) === 1,
    'A current snapshot suppresses a scan even if the target is missing');

symlink($second, $target);
unlink($first . '/source.php');
rmdir($first);
/* Age the private fixture snapshots without changing the test machine clock. */
$report['period'] = '2000-01';
file_put_contents($slots[0], json_encode($report, JSON_THROW_ON_ERROR));
$report['period'] = '2000-02';
$other = $directory . '/' . (basename($slots[0]) === 'snapshot-1.json' ? 'snapshot-0.json' : 'snapshot-1.json');
file_put_contents($other, json_encode($report, JSON_THROW_ON_ERROR));
chmod($other, 0600);
finishCensus(startCensus($target));
$latest = snapshot($slots[0]);
check($latest['period'] >= $period && $latest['dedup_id'] === $report['dedup_id']
    && file_get_contents($directory . '/token') === $token
    && $latest['application']['syntax']['(string)'] === '1'
    && $latest['application']['syntax']['(int)'] === '0'
    && snapshot($other)['period'] === '2000-02',
    'Release switch reuses identity and replaces the oldest snapshot');

finishCensus(startCensus('off', $target));
unlink($target);
finishCensus(startCensus($target));
$status = stateStatus($target);
check($status['mode'] === 'off' && $status['next_due_period'] === null
    && $status['last_local_period'] === $latest['period'],
    'Off suppresses collection and retains prior local state');

[$out, $err] = finishCensus(startCensus('on', $target));
$status = stateStatus($target);
check($out === '' && str_contains($err, 'submission is unavailable') && $status['mode'] === 'on'
    && $status['upload_available'] === false && $status['last_accepted_period'] === null,
    'Upload consent is stored without claiming an upload');
finishCensus(startCensus('local', $target));
check(stateStatus($target)['mode'] === 'local' && stateStatus($second)['last_local_period'] === null,
    'Local mode revokes upload consent and other targets have separate state');

$missing = $fixture . '/missing';
finishCensus(startCensus($missing), 1);
check(stateStatus($missing)['last_local_period'] === null, 'A failed scan leaves the month due');

chmod($directory, 0755);
[$out, $err] = finishCensus(startCensus('status', $target), 1);
check($out === '' && !str_contains($err, $directory), 'Unsafe permissions fail without leaking the state path');
?>
--CLEAN--
<?php
$fixture = __DIR__ . '/census_state_fixture';
if (is_dir($fixture)) {
    $entries = new RecursiveIteratorIterator(
        new RecursiveDirectoryIterator($fixture, FilesystemIterator::SKIP_DOTS),
        RecursiveIteratorIterator::CHILD_FIRST,
    );
    foreach ($entries as $entry) {
        if ($entry->isLink() || !$entry->isDir()) {
            unlink($entry->getPathname());
        } else {
            rmdir($entry->getPathname());
        }
    }
    rmdir($fixture);
}
?>
--EXPECT--
Fresh status leaves state absent
Explicit export leaves state absent
Concurrent due invocation succeeded
Concurrent due invocation succeeded
Concurrent first runs published one token and one snapshot
Private permissions
Status distinguishes local collection from accepted submission
A current snapshot suppresses a scan even if the target is missing
Release switch reuses identity and replaces the oldest snapshot
Off suppresses collection and retains prior local state
Upload consent is stored without claiming an upload
Local mode revokes upload consent and other targets have separate state
A failed scan leaves the month due
Unsafe permissions fail without leaking the state path
