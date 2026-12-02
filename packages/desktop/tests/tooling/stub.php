<?php

declare(strict_types=1);

/*
 * The recording stub of every external tool a build runs (ldd, php, tar,
 * dpkg-deb, appimagetool, rpmbuild, hdiutil, pkgbuild, codesign, ditto,
 * xcrun, wix, makeappx, signtool, powershell). The parity harness copies it
 * under each tool's name into the case's PATH.
 *
 * Each call appends one JSON line to $PAM_STUB_LOG: the tool, its
 * arguments (long ones by hash), the working directory and the variables a
 * build passes. A packaging tool writes, as its artifact, the listing of
 * the tree it was given (paths, types, modes, sizes, SHA-256, link
 * targets), so the staged trees of both implementations are compared
 * through the artifacts. What a tool answers comes from $PAM_STUB_CONFIG.
 */

$tool = basename($argv[0]);
$arguments = array_slice($argv, 1);
$work = (string) getenv('PAM_STUB_WORK');
$config = (string) getenv('PAM_STUB_CONFIG');

/** Process-specific names, alike in both implementations once normalized. */
function stub_normalize(string $text): string
{
    return (string) preg_replace('/\.pam-desktop-build-\d+-[0-9a-f]{16}/', '.pam-desktop-build-PID-RANDOM', $text);
}

function stub_listing(string $root): string
{
    if (!file_exists($root) && !is_link($root)) {
        return "missing {$root}\n";
    }
    $lines = [];
    $visit = static function (string $path, string $relative) use (&$visit, &$lines): void {
        clearstatcache(true, $path);
        if (is_link($path)) {
            $lines[] = "link {$relative} -> ".readlink($path);
            return;
        }
        $mode = sprintf('%o', fileperms($path) & 07777);
        if (is_dir($path)) {
            $lines[] = "dir {$mode} {$relative}";
            $names = scandir($path) ?: [];
            sort($names, SORT_STRING);
            foreach ($names as $name) {
                if ($name !== '.' && $name !== '..') {
                    $visit("{$path}/{$name}", $relative === '' ? $name : "{$relative}/{$name}");
                }
            }
            return;
        }
        $lines[] = "file {$mode} ".filesize($path).' '.hash_file('sha256', $path)." {$relative}";
    };
    $visit($root, '');
    return stub_normalize(implode("\n", $lines)."\n");
}

/** The value after `flag`. @param list<string> $arguments */
function stub_option(array $arguments, string $flag): ?string
{
    $index = array_search($flag, $arguments, true);
    return $index === false ? null : ($arguments[$index + 1] ?? null);
}

$recorded = array_map(static fn (string $argument): string => strlen($argument) > 300 ? 'sha256:'.hash('sha256', $argument) : $argument, $arguments);
$environment = [];
foreach (['ARCH', 'SOURCE_DATE_EPOCH', 'LD_LIBRARY_PATH', 'PAM_ARCHIVE_SOURCE', 'PAM_ARCHIVE_OUTPUT', 'PAM_ICON_SOURCE', 'PAM_ICON_OUTPUT'] as $name) {
    $value = getenv($name);
    if (is_string($value)) {
        $environment[$name] = $value;
    }
}
$line = json_encode(['tool' => $tool, 'args' => $recorded, 'cwd' => getcwd(), 'env' => $environment], JSON_UNESCAPED_SLASHES | JSON_UNESCAPED_UNICODE);
file_put_contents((string) getenv('PAM_STUB_LOG'), str_replace($work, '{work}', stub_normalize((string) $line))."\n", FILE_APPEND);

/** A configured answer: `<config>/<name>` holds `{"status": 0, "stdout": "", "stderr": ""}`. */
function stub_answer(string $config, string $name, string $work): ?int
{
    $file = "{$config}/{$name}.json";
    if (!is_file($file)) {
        return null;
    }
    $answer = json_decode((string) file_get_contents($file), true);
    fwrite(STDOUT, str_replace('{work}', $work, (string) ($answer['stdout'] ?? '')));
    fwrite(STDERR, str_replace('{work}', $work, (string) ($answer['stderr'] ?? '')));
    return (int) ($answer['status'] ?? 0);
}

$failure = stub_answer($config, "{$tool}.fail", $work);
if ($failure !== null) {
    exit($failure);
}

switch ($tool) {
    case 'ldd':
        $binary = basename((string) end($arguments));
        exit(stub_answer($config, "ldd-{$binary}", $work) ?? stub_answer($config, 'ldd', $work) ?? 0);
    case 'php':
        if (($arguments[0] ?? null) === '--version') {
            echo "PHP 8.5.0 (cli) (built: stub)\n";
            exit(0);
        }
        $script = $arguments[1] ?? '';
        $name = 'php-unknown';
        if (str_contains($script, "'extensionDir'")) {
            $name = 'php-probe';
        } else {
            foreach (['extension_usage', 'prebuild_components'] as $candidate) {
                $source = (string) file_get_contents(getenv('PAM_STUB_RESOURCES')."/{$candidate}.php");
                if (ltrim(substr($source, 5)) === ltrim($script) || substr($source, 5) === $script) {
                    $name = "php-{$candidate}";
                }
            }
        }
        exit(stub_answer($config, $name, $work) ?? 1);
    case 'tar':
        $output = stub_option($arguments, '-cf');
        $directory = stub_option($arguments, '-C');
        file_put_contents((string) $output, "tar\n".stub_listing("{$directory}/".end($arguments)));
        exit(0);
    case 'dpkg-deb':
        $count = count($arguments);
        file_put_contents($arguments[$count - 1], "deb\n".stub_listing($arguments[$count - 2]).stub_normalize((string) @file_get_contents($arguments[$count - 2].'/DEBIAN/control')));
        exit(0);
    case 'appimagetool':
        file_put_contents($arguments[1], "appimage\n".stub_listing($arguments[0]).(string) @file_get_contents($arguments[0].'/AppRun'));
        exit(0);
    case 'rpmbuild':
        $top = substr((string) stub_option($arguments, '--define'), strlen('_topdir '));
        $spec = (string) end($arguments);
        $text = (string) file_get_contents($spec);
        preg_match('/^cp -a (.*)\/\* /m', $text, $match);
        @mkdir("{$top}/RPMS/x86_64", 0755, true);
        file_put_contents("{$top}/RPMS/x86_64/app.rpm", "rpm\n".stub_normalize(str_replace($work, '{work}', $text)).stub_listing($match[1] ?? ''));
        exit(0);
    default:
        // hdiutil, pkgbuild, ditto, wix, makeappx: the last argument is the artifact.
        $output = end($arguments);
        if (is_string($output) && in_array($tool, ['hdiutil', 'pkgbuild', 'ditto', 'wix', 'makeappx', 'makeappx.exe'], true)) {
            file_put_contents($output, "{$tool}\n");
        }
        exit(0);
}
