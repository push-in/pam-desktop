<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Support;

/**
 * Runs programs the way `std::process::Command` does: a bare name is looked
 * up on `PATH`, `status()` shares the terminal, `output()` captures both
 * streams with stdin closed, and an exit reads `exit status: 1` or
 * `signal: 9 (SIGKILL)`.
 */
final class Process
{
    private const SIGNALS = [
        1 => 'SIGHUP', 2 => 'SIGINT', 3 => 'SIGQUIT', 4 => 'SIGILL', 5 => 'SIGTRAP', 6 => 'SIGABRT',
        7 => 'SIGBUS', 8 => 'SIGFPE', 9 => 'SIGKILL', 10 => 'SIGUSR1', 11 => 'SIGSEGV', 12 => 'SIGUSR2',
        13 => 'SIGPIPE', 14 => 'SIGALRM', 15 => 'SIGTERM', 16 => 'SIGSTKFLT', 17 => 'SIGCHLD',
        18 => 'SIGCONT', 19 => 'SIGSTOP', 20 => 'SIGTSTP', 21 => 'SIGTTIN', 22 => 'SIGTTOU',
        23 => 'SIGURG', 24 => 'SIGXCPU', 25 => 'SIGXFSZ', 26 => 'SIGVTALRM', 27 => 'SIGPROF',
        28 => 'SIGWINCH', 29 => 'SIGIO', 30 => 'SIGPWR', 31 => 'SIGSYS',
    ];

    /**
     * @param list<string> $command program, then its arguments
     * @param array<string, string> $environment added to the inherited one
     * @return array{code: ?int, signal: ?int, core: bool}
     * @throws ToolingError when the program cannot be started (the `io::Error` text)
     */
    public static function status(array $command, array $environment = [], ?string $directory = null): array
    {
        $command[0] = self::resolve($command[0], $environment);
        $process = @proc_open($command, [0 => STDIN, 1 => STDOUT, 2 => STDERR], $pipes, $directory, self::environment($environment), ['bypass_shell' => true]);
        if (!is_resource($process)) {
            throw new ToolingError(Rust::lastError());
        }
        $status = self::wait($process);
        clearstatcache(true);
        return $status;
    }

    /**
     * @param list<string> $command
     * @param array<string, string> $environment
     * @return array{code: ?int, signal: ?int, core: bool, stdout: string, stderr: string}
     * @throws ToolingError
     */
    public static function output(array $command, array $environment = [], ?string $directory = null): array
    {
        $command[0] = self::resolve($command[0], $environment);
        $null = DIRECTORY_SEPARATOR === '\\' ? 'NUL' : '/dev/null';
        $process = @proc_open($command, [0 => ['file', $null, 'r'], 1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes, $directory, self::environment($environment), ['bypass_shell' => true]);
        if (!is_resource($process)) {
            throw new ToolingError(Rust::lastError());
        }
        $streams = [1 => '', 2 => ''];
        $open = [1 => $pipes[1], 2 => $pipes[2]];
        foreach ($open as $pipe) {
            stream_set_blocking($pipe, false);
        }
        while ($open !== []) {
            $read = array_values($open);
            $write = null;
            $except = null;
            if (@stream_select($read, $write, $except, 1) === false) {
                break;
            }
            foreach ($open as $index => $pipe) {
                $chunk = fread($pipe, 65536);
                if ($chunk !== false && $chunk !== '') {
                    $streams[$index] .= $chunk;
                }
                if (feof($pipe)) {
                    fclose($pipe);
                    unset($open[$index]);
                }
            }
        }
        $status = self::wait($process);
        clearstatcache(true);
        return $status + ['stdout' => $streams[1], 'stderr' => $streams[2]];
    }

    /**

     * `ExitStatus::success`.

     * @param array{code: ?int, signal: ?int, core: bool} $status

     */
    public static function success(array $status): bool
    {
        return $status['code'] === 0;
    }

    /**

     * `ExitStatus`'s `Display` on Unix.

     * @param array{code: ?int, signal: ?int, core: bool} $status

     */
    public static function describe(array $status): string
    {
        if ($status['code'] !== null) {
            return DIRECTORY_SEPARATOR === '\\' ? "exit code: {$status['code']}" : "exit status: {$status['code']}";
        }
        $signal = (int) $status['signal'];
        $name = self::SIGNALS[$signal] ?? null;
        $text = $name === null ? "signal: {$signal}" : "signal: {$signal} ({$name})";
        return $status['core'] ? "{$text} (core dumped)" : $text;
    }

    /**
     * @param resource $process
     * @return array{code: ?int, signal: ?int, core: bool}
     */
    private static function wait($process): array
    {
        $delay = 1000;
        while (true) {
            $status = proc_get_status($process);
            if (!$status['running']) {
                break;
            }
            usleep($delay);
            $delay = min($delay * 2, 20000);
        }
        proc_close($process);
        if ($status['signaled']) {
            return ['code' => null, 'signal' => $status['termsig'], 'core' => false];
        }
        return ['code' => $status['exitcode'], 'signal' => null, 'core' => false];
    }

    /**
     * The program a bare name runs, found on `PATH` as `execvp` finds it.
     *
     * @param array<string, string> $environment
     * @throws ToolingError
     */
    public static function resolve(string $program, array $environment = []): string
    {
        if (str_contains($program, '/') || (DIRECTORY_SEPARATOR === '\\' && str_contains($program, '\\'))) {
            return $program;
        }
        $search = $environment['PATH'] ?? (getenv('PATH') ?: '');
        $denied = false;
        foreach (explode(PATH_SEPARATOR, $search) as $directory) {
            $candidate = Path::join($directory === '' ? '.' : $directory, $program);
            if (DIRECTORY_SEPARATOR === '\\') {
                foreach (str_contains($program, '.') ? [$candidate] : [$candidate.'.exe', $candidate] as $windows) {
                    if (is_file($windows)) {
                        return $windows;
                    }
                }
                continue;
            }
            if (is_file($candidate)) {
                if (is_executable($candidate)) {
                    return $candidate;
                }
                $denied = true;
            }
        }
        throw new ToolingError(Rust::osError($denied ? 13 : 2));
    }

    /**
     * @param array<string, string> $additions
     * @return array<string, string>|null
     */
    private static function environment(array $additions): ?array
    {
        if ($additions === []) {
            return null;
        }
        $environment = getenv();
        foreach ($additions as $name => $value) {
            $environment[$name] = $value;
        }
        return $environment;
    }
}
