#!/usr/bin/env php
<?php

declare(strict_types=1);

/*
 * The PHP channel proxy (docs/trace-format.md, "Proxy captures").
 *
 * Stands in for PHP between the PAM Desktop host and its worker: started by
 * the host as `PAM_DESKTOP_PHP=scripts/trace/channel-proxy.php`, it runs the
 * real PHP (`PAM_TRACE_PHP`, or `php` on PATH) with the same arguments,
 * forwards both pipes unchanged, and logs every framed message
 * (`u32 length LE · u8 type · payload`) as a `.pdt` script:
 *
 *   - worker → host messages as inputs: `< pump <ms>`, `< inbox`, then one
 *     `< worker 1 <kind> …` line per message read in one chunk;
 *   - host → worker messages as comments (`# > worker <type> x…`): they are
 *     what the core produced, and the trace driver writes them itself.
 *
 * The header (`@window`, `@platform`, `@development`, `@assets`) comes from
 * the environment the host gives its worker and the project's manifest. The
 * script feeds `crates/pam-desktop-ui/examples/trace_driver.rs` (and the C
 * driver later); its commits are the real frames of the application for the
 * engine goldens.
 *
 *   PAM_TRACE_PROXY_LOG=<file.pdt>   where to write (required; `-2`, `-3`…
 *                                    are appended for later workers of a
 *                                    development session)
 *   PAM_TRACE_PHP=<php>              the real interpreter (default `php`;
 *                                    words split on spaces: `pam exec`)
 */

const MAX_MESSAGE = 64 * 1024 * 1024;

$log = getenv('PAM_TRACE_PROXY_LOG');
if ($log === false || $log === '') {
    fwrite(STDERR, "channel-proxy: PAM_TRACE_PROXY_LOG is not set\n");
    exit(64);
}
$path = $log;
for ($n = 2; file_exists($path); $n++) {
    $path = preg_replace('/(\.pdt)?$/', "-{$n}$1", $log, 1);
}
$out = fopen($path, 'wb');
if ($out === false) {
    fwrite(STDERR, "channel-proxy: cannot write {$path}\n");
    exit(73);
}

$php = getenv('PAM_TRACE_PHP');
$php = ($php === false || $php === '') ? 'php' : $php;
// `pam exec` (the PHP 8.5 of PAM) is two words.
$command = array_merge(preg_split('/\s+/', trim($php)), array_slice($argv, 1));
$child = proc_open($command, [0 => ['pipe', 'r'], 1 => ['pipe', 'w'], 2 => STDERR], $pipes);
if (!is_resource($child)) {
    fwrite(STDERR, "channel-proxy: cannot start {$php}\n");
    exit(69);
}
[$toWorker, $fromWorker] = [$pipes[0], $pipes[1]];
$started = hrtime(true);

fwrite($out, "PDT1\n# channel proxy capture: ".implode(' ', array_map('basename', $command))."\n");
foreach (header_lines() as $line) {
    fwrite($out, $line."\n");
}

$hostInput = STDIN;
stream_set_blocking($hostInput, false);
stream_set_blocking($fromWorker, false);
$fromHostBuffer = '';
$fromWorkerBuffer = '';
$hostOpen = true;
$workerOpen = true;

while ($workerOpen) {
    $read = [$fromWorker];
    if ($hostOpen) {
        $read[] = $hostInput;
    }
    $write = null;
    $except = null;
    if (@stream_select($read, $write, $except, null) === false) {
        break;
    }
    foreach ($read as $stream) {
        $chunk = fread($stream, 65536);
        if ($stream === $hostInput) {
            if ($chunk === '' || $chunk === false) {
                if (feof($hostInput)) {
                    $hostOpen = false;
                    fclose($toWorker);
                }
                continue;
            }
            write_all($toWorker, $chunk);
            $fromHostBuffer .= $chunk;
            foreach (take_frames($fromHostBuffer) as [$type, $payload]) {
                fwrite($out, '# > worker '.$type.' x'.bin2hex($payload)."\n");
            }
        } else {
            if ($chunk === '' || $chunk === false) {
                if (feof($fromWorker)) {
                    $workerOpen = false;
                }
                continue;
            }
            write_all(STDOUT, $chunk);
            $fromWorkerBuffer .= $chunk;
            $frames = take_frames($fromWorkerBuffer);
            if ($frames !== []) {
                fwrite($out, '< pump '.elapsed_ms($started)."\n< inbox\n");
                foreach ($frames as [$type, $payload]) {
                    fwrite($out, worker_line($type, $payload)."\n");
                }
            }
        }
    }
}
if ($hostOpen) {
    fclose($toWorker);
}
fclose($fromWorker);
$status = proc_close($child);
fwrite($out, '< pump '.elapsed_ms($started)."\n< inbox\n< worker 1 exited -\n");
fclose($out);
exit($status < 0 ? 1 : $status);

function elapsed_ms(int $started): int
{
    return intdiv(hrtime(true) - $started, 1_000_000);
}

/** @param resource $stream */
function write_all($stream, string $bytes): void
{
    $blocking = stream_get_meta_data($stream)['blocked'] ?? true;
    stream_set_blocking($stream, true);
    while ($bytes !== '') {
        $written = fwrite($stream, $bytes);
        if ($written === false || $written === 0) {
            break;
        }
        $bytes = substr($bytes, $written);
    }
    fflush($stream);
    stream_set_blocking($stream, $blocking);
}

/**
 * Complete frames at the head of `$buffer`, removed from it.
 *
 * @return list<array{int, string}>
 */
function take_frames(string &$buffer): array
{
    $frames = [];
    while (strlen($buffer) >= 5) {
        $length = unpack('V', $buffer)[1];
        if ($length === 0 || $length > MAX_MESSAGE) {
            // Not the channel any more: keep the bytes flowing, stop parsing.
            $buffer = '';
            break;
        }
        if (strlen($buffer) < 4 + $length) {
            break;
        }
        $frames[] = [ord($buffer[4]), substr($buffer, 5, $length - 1)];
        $buffer = substr($buffer, 4 + $length);
    }

    return $frames;
}

function worker_line(int $type, string $payload): string
{
    switch ($type) {
        case 1:
            return '< worker 1 commit x'.bin2hex($payload);
        case 2:
            if (strlen($payload) >= 12) {
                $request = unpack('P', $payload)[1];
                $moduleLength = unpack('v', $payload, 8)[1];
                $methodLength = unpack('v', $payload, 10)[1];
                $module = substr($payload, 12, $moduleLength);
                $method = substr($payload, 12 + $moduleLength, $methodLength);
                $rest = substr($payload, 12 + $moduleLength + $methodLength);

                return '< worker 1 call '.unsigned($request).' '.pdt_string($module).' '
                    .pdt_string($method).' x'.bin2hex($rest);
            }
            break;
        case 3:
            if (strlen($payload) >= 10) {
                $request = unpack('P', $payload)[1];
                $operation = unpack('v', $payload, 8)[1];

                return '< worker 1 call-typed '.unsigned($request).' '.$operation.' x'
                    .bin2hex(substr($payload, 10));
            }
            break;
        case 4:
            return '< worker 1 error '.pdt_string($payload);
        case 5:
            return '< worker 1 ready';
        case 6:
            return '< worker 1 idle';
    }

    return '# unknown worker message '.$type.' x'.bin2hex($payload);
}

function unsigned(int $value): string
{
    return $value >= 0 ? (string) $value : sprintf('%u', $value);
}

/** A `.pdt` string: `"`, `\` and control characters escaped, UTF-8 kept. */
function pdt_string(string $text): string
{
    if (!mb_check_encoding($text, 'UTF-8')) {
        $text = mb_convert_encoding($text, 'UTF-8', 'UTF-8');
    }
    $escaped = '';
    $length = strlen($text);
    for ($i = 0; $i < $length; $i++) {
        $byte = $text[$i];
        $code = ord($byte);
        $escaped .= match (true) {
            $byte === '"' => '\\"',
            $byte === '\\' => '\\\\',
            $byte === "\n" => '\\n',
            $byte === "\t" => '\\t',
            $byte === "\r" => '\\r',
            $code < 0x20 || $code === 0x7f => sprintf('\\x%02x', $code),
            default => $byte,
        };
    }

    return '"'.$escaped.'"';
}

function f32(float $value): string
{
    return '#'.sprintf('%08x', unpack('N', pack('G', $value))[1]);
}

/** @return list<string> */
function header_lines(): array
{
    $root = (string) getenv('PAM_DESKTOP_PROJECT_ROOT');
    $manifest = [];
    if ($root !== '' && is_file($root.'/pam-desktop.json')) {
        $manifest = json_decode((string) file_get_contents($root.'/pam-desktop.json'), true) ?: [];
    }
    $window = is_array($manifest['window'] ?? null) ? $manifest['window'] : [];
    $title = (string) ($window['title'] ?? $manifest['name'] ?? 'PAM Desktop');
    $width = 960.0;
    $height = 640.0;
    if (isset($window['width'], $window['height'])) {
        $width = min(max((float) $window['width'], 120.0), 16384.0);
        $height = min(max((float) $window['height'], 120.0), 16384.0);
    }
    $remember = (bool) ($window['remember'] ?? true);
    if (preg_match('/^([0-9.]+)x([0-9.]+)$/', (string) getenv('PAM_DESKTOP_WINDOW'), $match) === 1) {
        // An explicit size wins over the last run's (Manifest::window).
        $width = min(max((float) $match[1], 120.0), 16384.0);
        $height = min(max((float) $match[2], 120.0), 16384.0);
        $remember = false;
    }
    $metrics = json_decode((string) getenv('PAM_BOOT_METRICS'), true);
    if (is_array($metrics) && isset($metrics['width'], $metrics['height'])) {
        // What the window really was (PAM_DESKTOP_WINDOW, a remembered size).
        $width = (float) $metrics['width'];
        $height = (float) $metrics['height'];
    }
    $minSize = isset($window['minWidth'], $window['minHeight'])
        ? '{'.f32(max((float) $window['minWidth'], 1.0)).' '.f32(max((float) $window['minHeight'], 1.0)).'}'
        : '-';
    $resizable = ($window['resizable'] ?? true) ? '1' : '0';

    return [
        '@window {'.pdt_string($title).' {'.f32($width).' '.f32($height).'} '.$minSize.' '.$resizable
            .' 1 - 0 '.($remember ? '1' : '0').'}',
        '@platform '.pdt_string((string) (getenv('PAM_DESKTOP_PLATFORM') ?: 'linux')),
        '@development '.(getenv('PAM_DESKTOP_MODE') === 'development' ? '1' : '0'),
        '@app-version '.pdt_string((string) ($manifest['version'] ?? '')),
        '@build '.pdt_string((string) ($manifest['build'] ?? '')),
        '@launch-url '.(($url = getenv('PAM_DESKTOP_LAUNCH_URL')) ? pdt_string($url) : '-'),
        '@assets '.pdt_string($root),
    ];
}
