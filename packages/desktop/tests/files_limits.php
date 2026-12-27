<?php

declare(strict_types=1);
// Standalone runs use the project autoloader; tests/run.php brings its own.
if (!class_exists(\Pam\Desktop\Protocol::class)) {
    require_once dirname(__DIR__, 3).'/vendor/autoload.php';
}

use Pam\Desktop\Diagnostics\ErrorReporter;
use Pam\Desktop\Internal\RuntimeSupervisor;
use Pam\Desktop\Internal\Wire;
use Pam\Desktop\ModuleResultStatus;
use Pam\Desktop\Modules\NativeModules;
use Pam\Desktop\Modules\NativeModuleTransport;
use Pam\Desktop\System\Files;

// File contents cross the bridge as base64 inside one wire map, so the
// documented limit (Files::MAX_CONTENT_BYTES, the host's
// PD_FILES_MAX_CONTENT_BYTES) is what fits next to the longest path the host
// accepts. The host side is checked by core/tests/unit (unit_modules.c).
(static function (): void {
    $check = static function (bool $condition, string $message): void {
        if (!$condition) {
            throw new RuntimeException($message);
        }
    };
    $transport = new class implements NativeModuleTransport {
        /** @var list<array{string, array<string, mixed>, int}> */
        public array $calls = [];
        public ?Closure $complete = null;

        public function invoke(int $requestId, string $module, string $method, string $payload, Closure $complete): void
        {
            $this->calls[] = [$method, Wire::decodeMap($payload), strlen($payload)];
            $this->complete = $complete;
        }
    };
    NativeModules::useTransport($transport);
    // Without a failure closure, the host failure is thrown from the module
    // callback and reaches App::onError() through the error reporter. (A
    // standalone run also reports LogicException "not booted" after each
    // dispatch; only the RuntimeExceptions are the module failures.)
    $reported = [];
    $listener = ErrorReporter::listen(static function (Throwable $error) use (&$reported): void {
        if ($error instanceof RuntimeException) {
            $reported[] = $error->getMessage();
        }
    });
    $limit = Files::MAX_CONTENT_BYTES;
    $refused = static function (Closure $call) use ($check, $limit): void {
        try {
            $call();
        } catch (InvalidArgumentException $error) {
            $check(
                $error->getMessage() === "File contents exceed the bridge limit of {$limit} bytes (".($limit + 1).' given).',
                'An oversized payload must name the limit in bytes: '.$error->getMessage(),
            );

            return;
        }
        throw new RuntimeException('Contents over Files::MAX_CONTENT_BYTES were accepted.');
    };

    try {
        $check($limit === 768_000, 'The documented content limit is 768,000 bytes.');
        $atLimit = str_repeat("\xff", $limit);
        $over = $atLimit."\x00";

        // write: the limit passes even with the longest path the host accepts.
        $written = false;
        Files::write(str_repeat('p', 4096), $atLimit, static function () use (&$written): void {
            $written = true;
        });
        [$method, $values, $size] = $transport->calls[0];
        $check($method === 'write' && base64_decode((string) $values['data'], true) === $atLimit, 'write sends the contents.');
        $check($size <= Wire::MAX_VALUE_BYTES, 'write at the limit fits one wire map.');
        ($transport->complete)(ModuleResultStatus::Success, '');
        $check($written, 'write calls back once the host wrote the file.');
        $refused(static fn (): int => Files::write('a.bin', $over));
        $check(count($transport->calls) === 1, 'An oversized write never reaches the host.');

        // write: host failures go to the failure closure when there is one.
        $message = null;
        Files::write('a.bin', 'x', null, static function (string $text) use (&$message): void {
            $message = $text;
        });
        ($transport->complete)(ModuleResultStatus::Failure, 'No space left on device');
        $check($message === 'No space left on device', 'write passes the host failure to $failure.');
        Files::write('a.bin', 'x');
        ($transport->complete)(ModuleResultStatus::Failure, 'No space left on device');
        $check($reported === ['No space left on device'], 'write without $failure still reports the host failure.');

        // read: a file over the limit reaches the failure closure, not the callback.
        $contents = null;
        $message = null;
        Files::read('big.bin', static function (string $data) use (&$contents): void {
            $contents = $data;
        }, static function (string $text) use (&$message): void {
            $message = $text;
        });
        $hostLimit = "File contents exceed the bridge limit of {$limit} bytes";
        ($transport->complete)(ModuleResultStatus::Failure, $hostLimit);
        $check($contents === null && $message === $hostLimit, 'read passes the host failure to $failure.');
        Files::read('limit.bin', static function (string $data) use (&$contents): void {
            $contents = $data;
        });
        ($transport->complete)(ModuleResultStatus::Success, Wire::map(['data' => base64_encode($atLimit)]));
        $check($contents === $atLimit, 'read returns contents at the limit.');
        Files::read('big.bin', static fn (string $data): null => null);
        ($transport->complete)(ModuleResultStatus::Failure, $hostLimit);
        $check(
            $reported === ['No space left on device', $hostLimit],
            'read without $failure still reports the host failure.',
        );

        // save: the same limit, checked before the dialog opens.
        $calls = count($transport->calls);
        Files::save($atLimit, 'report.csv', static fn (bool $saved): null => null, null, str_repeat('t', 512));
        [$method, $values, $size] = $transport->calls[$calls];
        $check($method === 'save' && $size <= Wire::MAX_VALUE_BYTES, 'save at the limit fits one wire map.');
        ($transport->complete)(ModuleResultStatus::Success, Wire::map(['saved' => true]));
        $refused(static fn (): int => Files::save($over, 'report.csv', static fn (bool $saved): null => null));
        $check(count($transport->calls) === $calls + 1, 'An oversized save never opens the dialog.');
        // The refused save did not leave the dialog marked as open.
        Files::save('a', 'a.csv', static fn (bool $saved): null => null);
        $check(count($transport->calls) === $calls + 2, 'A refused save keeps the next one possible.');
        ($transport->complete)(ModuleResultStatus::Success, Wire::map(['saved' => false]));
        $check(count($reported) === 2, 'Only the two failures without a closure reached the error reporter.');
    } finally {
        ErrorReporter::unsubscribe($listener);
        RuntimeSupervisor::reset();
        NativeModules::useTransport(null);
    }
    echo "PASS Files read/write/save content limit (768,000 bytes, exact bound and bound + 1)\n";
})();
