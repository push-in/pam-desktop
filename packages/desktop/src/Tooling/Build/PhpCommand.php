<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Build;

use Pam\Desktop\Tooling\Support\Path;
use Pam\Desktop\Tooling\Support\Platform;
use Pam\Desktop\Tooling\Support\Process;
use Pam\Desktop\Tooling\Support\Rust;
use Pam\Desktop\Tooling\Support\ToolingError;
use Pam\Desktop\Tooling\Windows\PeImports;

/**
 * The PHP a build bundles, found as the host finds the PHP that runs an
 * application: `PAM_DESKTOP_PHP`, then `pam` (on `PATH` or where the PAM
 * installer puts it), then `php`. On Windows: `PAM_DESKTOP_PHP`, the PHP
 * PAM Desktop installed, then `php.exe`.
 *
 * Where the host would download a runtime (PAM, or the official PHP for
 * Windows), the tooling uses the PHP it runs on: one is always at hand.
 */
final class PhpCommand
{
    private const VC_REDIST = 'https://aka.ms/vs/17/release/vc_redist.x64.exe';

    /** @return array{string, list<string>} the program and what it takes before the worker */
    public static function find(Platform $platform): array
    {
        $explicit = getenv('PAM_DESKTOP_PHP');
        if (is_string($explicit)) {
            return [$explicit, []];
        }
        $onPath = static function (string $name): ?string {
            foreach (explode(PATH_SEPARATOR, (string) getenv('PATH')) as $directory) {
                // Relative entries would run a `php` planted in the application's checkout.
                if (!Path::isAbsolute($directory)) {
                    continue;
                }
                $candidate = Path::join($directory, $name);
                if (is_file($candidate)) {
                    return $candidate;
                }
            }
            return null;
        };
        if ($platform->windows()) {
            $php = self::installedWindowsPhp() ?? $onPath('php.exe');
            if ($php !== null) {
                $problem = self::missingWindowsRuntime($php);
                if ($problem !== null) {
                    fwrite(STDERR, "pam-desktop: {$problem}\n");
                }
                return [$php, []];
            }
            return self::running() ?? ['php.exe', []];
        }
        // `pam` inside a PAM installation is the bare binary: its `pam-run`
        // launcher sets up the private libraries it needs.
        $pam = static function (string $path): array {
            $launcher = Path::withFileName($path, 'pam-run');
            if (Path::fileName($path) === 'pam' && is_file($launcher)) {
                $path = $launcher;
            }
            return [$path, ['exec']];
        };
        $found = $onPath('pam');
        if ($found !== null) {
            return $pam($found);
        }
        $installed = self::installedPam();
        if ($installed !== null && is_file($installed)) {
            return $pam($installed);
        }
        $php = $onPath('php');
        if ($php !== null) {
            return [$php, []];
        }
        $running = self::running();
        if ($running !== null && Path::fileName($running[0]) === 'pam') {
            return $pam($running[0]);
        }
        return $running ?? ['php', []];
    }

    /** @return array{string, list<string>}|null the PHP that runs the tooling */
    private static function running(): ?array
    {
        return is_file(PHP_BINARY) ? [PHP_BINARY, []] : null;
    }

    /** Where the PAM installer links `pam`: `$XDG_BIN_HOME` or `~/.local/bin`. */
    private static function installedPam(): ?string
    {
        $bin = getenv('XDG_BIN_HOME');
        if (is_string($bin)) {
            return Path::join($bin, 'pam');
        }
        $home = getenv('HOME');
        return is_string($home) ? Path::join($home, '.local/bin', 'pam') : null;
    }

    /** The newest verified runtime of PHP 8.5 in `%LOCALAPPDATA%\PAM Desktop\php`. */
    private static function installedWindowsPhp(): ?string
    {
        $base = getenv('LOCALAPPDATA');
        if (!is_string($base) || $base === '') {
            return null;
        }
        $root = Path::join($base, 'PAM Desktop', 'php');
        $entries = @scandir($root);
        if ($entries === false) {
            return null;
        }
        $versions = [];
        foreach ($entries as $name) {
            if (preg_match('/^8\.5\.[0-9.\-]{1,16}$/D', $name) !== 1) {
                continue;
            }
            $directory = Path::join($root, $name);
            $php = Path::join($directory, 'php.exe');
            if (is_file(Path::join($directory, 'pam-desktop-verified')) && is_file($php)) {
                $order = array_map(
                    static fn (string $part): int => (preg_match('/^[0-9]+$/D', $part) === 1 && strlen($part) <= 10 && (int) $part <= 0xFFFFFFFF) ? (int) $part : 0,
                    explode('.', str_replace('-', '.', $name)),
                );
                $versions[] = [$order, $php];
            }
        }
        if ($versions === []) {
            return null;
        }
        // Compared part by part, as Rust orders a `Vec<u32>`.
        usort($versions, static function (array $left, array $right): int {
            foreach ($left[0] as $index => $part) {
                if (!array_key_exists($index, $right[0])) {
                    return 1;
                }
                if ($part !== $right[0][$index]) {
                    return $part <=> $right[0][$index];
                }
            }
            return count($left[0]) <=> count($right[0]) ?: strcmp($left[1], $right[1]);
        });
        return end($versions)[1];
    }

    /** Why the official php.exe cannot start here: a missing Visual C++ runtime. */
    private static function missingWindowsRuntime(string $php): ?string
    {
        $directory = Path::parent($php);
        if ($directory === null) {
            return null;
        }
        $systemRoot = getenv('SystemRoot');
        $system = Path::join(is_string($systemRoot) && $systemRoot !== '' ? $systemRoot : 'C:\\Windows', 'System32');
        $missing = array_values(array_filter(PeImports::missingVcRuntime($directory, [$php]), static fn (string $name): bool => !is_file(Path::join($system, $name))));
        if ($missing !== []) {
            return "{$php} needs ".implode(', ', $missing).', from the Visual C++ Redistributable 2015-2022 (x64): install it from '.self::VC_REDIST;
        }
        // PHP also refuses a Visual C++ runtime older than the one it was built with: ask it.
        try {
            $output = Process::output([$php, '-n', '-r', 'echo PHP_VERSION;']);
        } catch (ToolingError) {
            return null;
        }
        if (Process::success($output)) {
            return null;
        }
        $said = '';
        foreach ([...explode("\n", Rust::lossy($output['stderr'])), ...explode("\n", Rust::lossy($output['stdout']))] as $line) {
            if (Rust::trim($line) !== '') {
                $said = Rust::trim($line);
                break;
            }
        }
        return "{$php} does not start ({$said}); install or update the Visual C++ Redistributable 2015-2022 (x64) from ".self::VC_REDIST;
    }
}
