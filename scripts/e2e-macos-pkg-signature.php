<?php

declare(strict_types=1);

/*
 * macOS only, run by scripts/e2e-macos-pkg-signature.sh once a test keychain
 * holds two self-signed installer certificates with the same name: the
 * Developer ID Installer check of signed PKG builds against the real
 * `security`, `pkgbuild` and `pkgutil`.
 *
 *   php scripts/e2e-macos-pkg-signature.php <identity name> <work dir>
 */

use Pam\Desktop\Tooling\Build\InstallerIdentity;
use Pam\Desktop\Tooling\Support\Process;
use Pam\Desktop\Tooling\Support\ToolingError;

spl_autoload_register(static function (string $class): void {
    $prefix = 'Pam\\Desktop\\';
    if (str_starts_with($class, $prefix)) {
        $file = dirname(__DIR__).'/packages/desktop/src/'.str_replace('\\', '/', substr($class, strlen($prefix))).'.php';
        if (is_file($file)) {
            require $file;
        }
    }
});

[, $name, $work] = $argv + [null, '', ''];
$fail = static function (string $message): never {
    fwrite(STDERR, "FAILED: {$message}\n");
    exit(1);
};
$refused = static function (callable $run, string $needle) use ($fail): void {
    try {
        $run();
    } catch (ToolingError $error) {
        if (!str_contains($error->getMessage(), $needle)) {
            $fail("expected '{$needle}' in '{$error->getMessage()}'");
        }
        echo "refused as expected: {$error->getMessage()}\n";
        return;
    }
    $fail("expected a refusal with '{$needle}'");
};

// 1. Before the build, a self-signed certificate is refused.
putenv(InstallerIdentity::ALLOW_VARIABLE);
$refused(static fn () => InstallerIdentity::resolve($name), 'not by the Developer ID Certification Authority G2');

// 2. With the escape variable the build goes on, and pkgbuild gets the
//    SHA-1 hash of the certificate checked: from the full name, from a part
//    of it in another case, and from the hash written with colons.
putenv(InstallerIdentity::ALLOW_VARIABLE.'=1');
$sign = InstallerIdentity::resolve($name);
if (preg_match('/^[0-9A-F]{40}$/', $sign) !== 1) {
    $fail("'{$name}' should be passed by hash, got '{$sign}'");
}
$part = strtolower(substr($name, strlen('Developer ID Installer: ')));
$fromPart = InstallerIdentity::resolve($part);
if (preg_match('/^[0-9A-F]{40}$/', $fromPart) !== 1) {
    $fail("'{$part}' should resolve to a hash, got '{$fromPart}'");
}
echo "'{$part}' resolves to {$fromPart}\n";
$colons = implode(':', str_split(strtolower($sign), 2));
if (($fromColons = InstallerIdentity::resolve($colons)) !== $sign) {
    $fail("'{$colons}' should resolve to {$sign}, got '{$fromColons}'");
}
echo "pkgbuild --sign {$sign}\n";
$root = "{$work}/root/Applications/Example.app/Contents";
if (!is_dir($root) && !mkdir($root, 0o755, true)) {
    $fail("cannot create {$root}");
}
file_put_contents("{$root}/Info.plist", '<?xml version="1.0" encoding="UTF-8"?><plist version="1.0"><dict/></plist>');
$package = "{$work}/Example.pkg";
$build = Process::status(['pkgbuild', '--root', "{$work}/root", '--identifier', 'com.example.pam-desktop-ci', '--version', '1.0.0', '--sign', $sign, '--timestamp', $package]);
if (!Process::success($build)) {
    $fail('pkgbuild failed with '.Process::describe($build));
}

// 3. After the build: pkgutil's real output, read by the same parser.
$check = Process::output(['pkgutil', '--check-signature', $package]);
echo $check['stdout'];
$chain = InstallerIdentity::chain($check['stdout']);
if (count($chain) < 1 || $chain[0]['name'] !== $name || strlen($chain[0]['sha256']) !== 64) {
    $fail('the chain of pkgutil was not read: '.json_encode($chain));
}
$certificates = InstallerIdentity::certificates(Process::output(['security', 'find-certificate', '-a', '-p'])['stdout']);
foreach ([$sign, $fromPart] as $hash) {
    $signed = array_values(array_filter($certificates, static fn (array $certificate): bool => $certificate['sha1'] === $hash && $certificate['name'] === $name));
    if (count($signed) !== 1) {
        $fail("the certificate {$hash} named '{$name}' is not in the keychain list");
    }
}
InstallerIdentity::verifyPackage($package);
echo "the escape variable lets the package through, with a warning\n";
putenv(InstallerIdentity::ALLOW_VARIABLE);
$refused(static fn () => InstallerIdentity::verifyPackage($package), 'is not signed through the Developer ID Certification Authority G2');
echo "e2e macOS pkg signature: passed\n";
