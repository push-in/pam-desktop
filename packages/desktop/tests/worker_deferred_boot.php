<?php

declare(strict_types=1);

/** @var Closure(bool, string): void $assert */

// A worker started before the window (PAM_BOOT_DEFERRED=1) takes its boot
// environment from the first host message, and ends quietly when the host
// goes away before sending it.
$deferredBootRun = static function (string $stdin): array {
    $directory = sys_get_temp_dir().'/pam-deferred-boot-'.bin2hex(random_bytes(6));
    mkdir($directory);
    file_put_contents($directory.'/index.php', <<<'PHP'
        <?php
        fwrite(STDERR, getenv('PAM_BOOT_METRICS').'|'.getenv('PAM_SYSTEM_DARK').'|'.var_export(getenv('PAM_BOOT_DEFERRED'), true));
        // No application (and no autoloader) behind this entry: end here.
        exit(0);
        PHP);
    $environment = getenv();
    $environment['PAM_BOOT_DEFERRED'] = '1';
    unset($environment['PAM_BOOT_METRICS'], $environment['PAM_SYSTEM_DARK']);
    $process = proc_open(
        [PHP_BINARY, dirname(__DIR__).'/bin/pam-desktop-worker', $directory.'/index.php'],
        [0 => ['pipe', 'r'], 1 => ['pipe', 'w'], 2 => ['pipe', 'w']],
        $pipes,
        $directory,
        $environment,
    );
    fwrite($pipes[0], $stdin);
    fclose($pipes[0]);
    stream_get_contents($pipes[1]);
    $errors = (string) stream_get_contents($pipes[2]);
    fclose($pipes[1]);
    fclose($pipes[2]);
    $status = proc_close($process);
    unlink($directory.'/index.php');
    rmdir($directory);

    return [$status, $errors];
};

$deferredBootPayload = "PAM_BOOT_METRICS\0{\"width\":1400}\0PAM_SYSTEM_DARK\0001\0";
[$deferredStatus, $deferredErrors] = $deferredBootRun(
    pack('VC', strlen($deferredBootPayload) + 1, Pam\Desktop\Host\Channel::BOOT).$deferredBootPayload,
);
$assert(
    $deferredStatus === 0,
    "A deferred worker should boot once the host sends its environment (exit {$deferredStatus}): ".$deferredErrors,
);
$assert(
    str_contains($deferredErrors, '{"width":1400}|1|false'),
    'A deferred worker should see the boot environment, without PAM_BOOT_DEFERRED: '.$deferredErrors,
);

[$abandonedStatus, $abandonedErrors] = $deferredBootRun('');
$assert($abandonedStatus === 0, 'A deferred worker should end quietly when the host goes away.');
$assert($abandonedErrors === '', 'A deferred worker should not run the entry without its environment.');
