<?php

declare(strict_types=1);

/*
 * Parity harness of the PHP tooling (`init`, `build`, `update-key`,
 * `publish-update`) against the Rust host it replaces.
 *
 *   php tests/tooling/parity.php --reference=<pam-desktop host binary> [--work=<dir>] [--filter=text] [--self-test] [--keep] [--verbose] [--show]
 *
 * Every case builds a scratch project, runs the command once with the Rust
 * host and once through `php bin/pam-desktop` (PAM_DESKTOP_HOST pointing at
 * the same binary, which a build ships), in the same absolute directory,
 * and compares exit code, stdout, stderr, the calls recorded by the tool
 * stubs and the whole tree left behind (paths, types, modes, bytes, link
 * targets). Every external tool (ldd, php, tar, dpkg-deb, appimagetool,
 * rpmbuild...) is a recording stub (stub.php): PATH holds only the case's
 * stub directory, and a proxy on a closed port catches any network use.
 * `--self-test` runs the reference against itself.
 */

$options = getopt('', ['reference:', 'work::', 'filter::', 'self-test', 'keep', 'verbose', 'show']);
$reference = $options['reference'] ?? getenv('PAM_DESKTOP_REFERENCE');
if (!is_string($reference) || !is_file($reference)) {
    fwrite(STDERR, "usage: php tests/tooling/parity.php --reference=<pam-desktop host binary> [--work=dir] [--filter=text] [--self-test]\n");
    exit(2);
}
$reference = (string) realpath($reference);
$package = dirname(__DIR__, 2);
$work = rtrim((string) ($options['work'] ?? sys_get_temp_dir().'/pam-desktop-tooling-parity'), '/');
$filter = $options['filter'] ?? null;
$selfTest = isset($options['self-test']);

require __DIR__.'/parity_cases.php';

$cases = pam_desktop_parity_cases();
$passed = 0;
$failed = [];
foreach ($cases as $case) {
    if ($filter !== null && !str_contains($case['name'], (string) $filter)) {
        continue;
    }
    $results = [];
    foreach ([true, $selfTest] as $index => $rust) {
        $results[$index] = parity_run_case($case, $rust, $work, $package, $reference);
    }
    if (isset($options['show'])) {
        foreach ($results[0]['outputs'] as $output) {
            echo "--- {$case['name']}: {$output['args']} => {$output['status']}\n{$output['stdout']}{$output['stderr']}";
        }
    }
    $difference = parity_compare($results[0], $results[1]);
    if ($difference === null) {
        $passed++;
        if (isset($options['verbose'])) {
            echo "ok   {$case['name']}\n";
        }
    } else {
        $failed[] = $case['name'];
        echo "FAIL {$case['name']}\n{$difference}\n";
    }
}
if (!isset($options['keep'])) {
    parity_remove($work);
    parity_remove("{$work}.cache");
}
echo ($selfTest ? 'self-test ' : '')."parity: {$passed}/".($passed + count($failed))." cases identical\n";
exit($failed === [] ? 0 : 1);

/**
 * Builds the case in a fresh `$work` and runs its commands with the Rust
 * host (`$rust`) or the PHP tooling.
 *
 * @param array{name: string, setup: Closure, commands: list<array<string, mixed>>} $case
 * @return array{outputs: list<array<string, mixed>>, tree: array<string, string>}
 */
function parity_run_case(array $case, bool $rust, string $work, string $package, string $reference): array
{
    parity_remove($work);
    foreach (['bin', 'home', 'tmp', 'stub'] as $directory) {
        mkdir("{$work}/{$directory}", 0755, true);
    }
    $stub = '#!'.PHP_BINARY." -n\n".(string) file_get_contents(__DIR__.'/stub.php');
    foreach ($case['tools'] ?? pam_desktop_linux_tools() as $tool) {
        file_put_contents("{$work}/bin/{$tool}", $stub);
        chmod("{$work}/bin/{$tool}", 0755);
    }
    $environment = [
        'PATH' => "{$work}/bin",
        'HOME' => "{$work}/home",
        'LC_ALL' => 'C',
        'TMPDIR' => "{$work}/tmp",
        'PAM_STUB_WORK' => $work,
        'PAM_STUB_LOG' => "{$work}/stub.log",
        'PAM_STUB_CONFIG' => "{$work}/stub",
        'PAM_STUB_RESOURCES' => "{$package}/resources/build",
        // The host a PHP build ships, and the one the Rust host is itself.
        'PAM_DESKTOP_HOST' => $reference,
        'http_proxy' => 'http://127.0.0.1:9',
        'https_proxy' => 'http://127.0.0.1:9',
        'HTTP_PROXY' => 'http://127.0.0.1:9',
        'HTTPS_PROXY' => 'http://127.0.0.1:9',
        'ALL_PROXY' => 'http://127.0.0.1:9',
        'no_proxy' => '',
    ];
    if (isset($case['before'])) {
        ($case['before'])($work);
    }
    $case['setup']($work);
    $outputs = [];
    foreach ($case['commands'] as $command) {
        if (isset($command['step'])) {
            $command['step']($work);
            continue;
        }
        $env = array_filter(array_merge($environment, $command['env'] ?? []), static fn ($value): bool => $value !== null);
        $env = array_map(static fn (string $value): string => str_replace('{work}', $work, $value), $env);
        $arguments = array_map(static fn (string $argument): string => str_replace('{work}', $work, $argument), $command['args']);
        $program = $rust ? [$reference] : [PHP_BINARY, '-n', "{$package}/bin/pam-desktop"];
        $cwd = "{$work}/".($command['cwd'] ?? 'app');
        if (!is_dir($cwd)) {
            mkdir($cwd, 0755, true);
        }
        $pipes = [];
        $process = proc_open(
            [...$program, ...$arguments],
            [0 => ['file', '/dev/null', 'r'], 1 => ['file', "{$work}/.stdout", 'w'], 2 => ['file', "{$work}/.stderr", 'w']],
            $pipes,
            $cwd,
            $env,
        );
        $status = is_resource($process) ? proc_close($process) : -1;
        $outputs[] = [
            'args' => implode(' ', $command['args']),
            'status' => $status,
            'stdout' => parity_normalize((string) file_get_contents("{$work}/.stdout"), $work, $command),
            'stderr' => parity_normalize((string) file_get_contents("{$work}/.stderr"), $work, $command),
        ];
        unlink("{$work}/.stdout");
        unlink("{$work}/.stderr");
    }
    return ['outputs' => $outputs, 'tree' => parity_snapshot($work, $case['random'] ?? [])];
}

/** @param array<string, mixed> $command */
function parity_normalize(string $text, string $work, array $command): string
{
    $text = str_replace($work, '{work}', $text);
    $text = (string) preg_replace('/\.pam-desktop-build-\d+-[0-9a-f]{16}/', '.pam-desktop-build-PID-RANDOM', $text);
    if ($command['random'] ?? false) {
        // A new update key is random.
        $text = (string) preg_replace('/\b[0-9a-f]{64}\b/', 'HEX64', $text);
    }
    return $text;
}

/**
 * Path => description of everything under `$root` (sorted). Files listed in
 * `$random` are compared by mode and size only.
 *
 * @param list<string> $random
 * @return array<string, string>
 */
function parity_snapshot(string $root, array $random): array
{
    $entries = [];
    $iterator = new RecursiveIteratorIterator(
        new RecursiveDirectoryIterator($root, FilesystemIterator::SKIP_DOTS),
        RecursiveIteratorIterator::SELF_FIRST,
    );
    foreach ($iterator as $path => $info) {
        $path = (string) $path;
        $relative = substr($path, strlen($root) + 1);
        $mode = sprintf('%o', (is_link($path) ? 0 : fileperms($path)) & 07777);
        if (is_link($path)) {
            $entries[$relative] = 'link '.str_replace($root, '{work}', (string) readlink($path));
        } elseif (is_dir($path)) {
            $entries[$relative] = "dir {$mode}";
        } elseif (!is_file($path)) {
            $entries[$relative] = "special {$mode}";
        } elseif (in_array($relative, $random, true)) {
            $entries[$relative] = "file {$mode} ".filesize($path).' bytes';
        } else {
            $entries[$relative] = "file {$mode} ".hash_file('sha256', $path);
        }
    }
    ksort($entries, SORT_STRING);
    return $entries;
}

/** @param array{outputs: list<array<string, mixed>>, tree: array<string, string>} $expected @param array{outputs: list<array<string, mixed>>, tree: array<string, string>} $actual */
function parity_compare(array $expected, array $actual): ?string
{
    $report = [];
    foreach ($expected['outputs'] as $index => $output) {
        $other = $actual['outputs'][$index];
        foreach (['status', 'stdout', 'stderr'] as $field) {
            if ($output[$field] !== $other[$field]) {
                $report[] = "  [{$output['args']}] {$field} differs\n".parity_diff((string) $output[$field], (string) $other[$field]);
            }
        }
    }
    $paths = array_unique([...array_keys($expected['tree']), ...array_keys($actual['tree'])]);
    sort($paths, SORT_STRING);
    foreach ($paths as $path) {
        $left = $expected['tree'][$path] ?? '(absent)';
        $right = $actual['tree'][$path] ?? '(absent)';
        if ($left !== $right) {
            $report[] = "  tree {$path}: rust={$left} php={$right}";
        }
    }
    return $report === [] ? null : implode("\n", array_slice($report, 0, 40));
}

function parity_diff(string $expected, string $actual): string
{
    $left = explode("\n", $expected);
    $right = explode("\n", $actual);
    $lines = [];
    for ($index = 0; $index < max(count($left), count($right)); $index++) {
        $a = $left[$index] ?? '(eof)';
        $b = $right[$index] ?? '(eof)';
        if ($a !== $b) {
            $lines[] = '    rust: '.var_export($a, true)."\n    php:  ".var_export($b, true);
            if (count($lines) >= 4) {
                break;
            }
        }
    }
    return implode("\n", $lines);
}

function parity_remove(string $path): void
{
    if (is_link($path) || (file_exists($path) && !is_dir($path))) {
        unlink($path);
        return;
    }
    if (!is_dir($path)) {
        return;
    }
    chmod($path, 0755);
    foreach (scandir($path) ?: [] as $entry) {
        if ($entry !== '.' && $entry !== '..') {
            parity_remove("{$path}/{$entry}");
        }
    }
    rmdir($path);
}
