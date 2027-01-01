<?php

declare(strict_types=1);

// The Developer ID Installer certificate of signed `.pkg` builds: only the
// G2 authority keeps installing after 2027-02-01 (InstallerIdentity). The
// certificates in Fixtures/installer-identity are test certificates (no
// private key here): g2 and g2soon (10 days) from a stand-in "Developer ID
// Certification Authority" with OU G2, previous from one with OU "Apple
// Certification Authority", selfsigned and other self-signed. The pkgutil
// outputs follow `pkgutil --check-signature`, with the real SHA-256 of
// Apple's DeveloperIDG2CA.cer, DeveloperIDCA.cer and Apple Root CA.

use Pam\Desktop\Tooling\Build\InstallerIdentity;
use Pam\Desktop\Tooling\Support\ToolingError;

$assert ??= static function (bool $condition, string $message): void {
    if (!$condition) {
        fwrite(STDERR, $message."\n");
        exit(1);
    }
};

if (!function_exists('openssl_x509_parse')) {
    $failed = false;
    try {
        InstallerIdentity::certificates('');
    } catch (ToolingError $error) {
        $failed = str_contains($error->getMessage(), "PHP's openssl extension");
    }
    $assert($failed, 'without openssl a signed PKG build says what is missing');
    return;
}

$identityFixtures = __DIR__.'/Fixtures/installer-identity';
$identityPem = static fn (string ...$names): string => implode('', array_map(static fn (string $name): string => (string) file_get_contents("{$identityFixtures}/{$name}.pem"), $names));
$identityFails = static function (callable $run, string ...$needles) use ($assert): void {
    try {
        $run();
    } catch (ToolingError $error) {
        foreach ($needles as $needle) {
            $assert(str_contains($error->getMessage(), $needle), "expected '{$needle}' in '{$error->getMessage()}'");
        }
        return;
    }
    $assert(false, 'expected a ToolingError with '.implode(', ', $needles));
};
$name = 'Developer ID Installer: Example Corp (ABCDE12345)';

// Reading the keychain's PEM list.
$all = InstallerIdentity::certificates($identityPem('other', 'g2', 'previous', 'selfsigned', 'g2soon')."\nnot a certificate\n");
$assert(count($all) === 5, 'every certificate of the PEM list is read');
[$other, $g2, $previous, $self, $soon] = $all;
$der = base64_decode(preg_replace('/-----[A-Z ]+-----|\s+/', '', (string) file_get_contents("{$identityFixtures}/g2.pem")) ?? '', true);
$assert($g2['sha1'] === strtoupper(sha1((string) $der)), 'the SHA-1 hash is the one of the DER certificate');
$assert($g2['name'] === $name && $g2['issuerName'] === 'Developer ID Certification Authority' && $g2['issuerUnit'] === 'G2', 'name, issuer and issuer unit of a G2 certificate');
$assert($previous['issuerUnit'] === 'Apple Certification Authority', 'the previous authority is told by its unit');
$assert($self['issuerName'] === $name && $self['issuerUnit'] === '', 'a self-signed certificate is its own issuer');
// The fixtures were made on the same day, for 365 and 10 days: the tests
// run on that day, not on the clock, so they do not expire.
$now = $soon['notAfter'] - 10 * 86400;
$assert($g2['notAfter'] - $now === 365 * 86400 && $previous['notAfter'] - $now === 365 * 86400, 'the expiry is read');

// One G2 certificate with the name: signed by name, no warning.
$choice = InstallerIdentity::choose($name, [$other, $g2], $now, false);
$assert($choice === ['sign' => $name, 'warnings' => []], 'a single G2 certificate signs by its name');
// Also named by its SHA-1 hash, with spaces or colons and in lowercase.
$spaced = strtolower(implode(' ', str_split($g2['sha1'], 2)));
$assert(InstallerIdentity::choose($spaced, $all, $now, false)['sign'] === $spaced, 'a SHA-1 hash names one certificate');

// The old and the new certificate with the same name: the G2 one, by hash.
$choice = InstallerIdentity::choose($name, [$previous, $g2], $now, false);
$assert($choice['sign'] === $g2['sha1'], 'with two certificates of the same name the G2 one is chosen by hash');
$assert(count($choice['warnings']) === 1 && str_contains($choice['warnings'][0], "2 certificates are named '{$name}'") && str_contains($choice['warnings'][0], $g2['sha1']), 'the choice is reported');
// Two G2 certificates (a renewal): the one valid the longest.
$assert(InstallerIdentity::choose($name, [$soon, $g2], $now, false)['sign'] === $g2['sha1'], 'the renewed certificate wins');

// Only the previous authority, or a self-signed certificate: refused before the build.
$identityFails(static fn () => InstallerIdentity::choose($name, [$previous], $now, false),
    "is issued by 'Developer ID Certification Authority' (OU 'Apple Certification Authority'), not by the Developer ID Certification Authority G2",
    'from 2027-02-01', InstallerIdentity::NOTICE, 'PAM_MACOS_INSTALLER_ALLOW_PREVIOUS_CA=1');
$identityFails(static fn () => InstallerIdentity::choose($name, [$self], $now, false), "is issued by '{$name}', not by the Developer ID Certification Authority G2");
// With the escape variable: a warning, and the build goes on.
$choice = InstallerIdentity::choose($name, [$self], $now, true);
$assert($choice['sign'] === $name && count($choice['warnings']) === 1 && str_contains($choice['warnings'][0], 'macOS will not install the package from 2027-02-01; PAM_MACOS_INSTALLER_ALLOW_PREVIOUS_CA is set'), 'the escape variable turns the refusal into a warning');

// Expiry: a warning within 30 days, with the date; expired is refused.
$choice = InstallerIdentity::choose($name, [$soon], $now, false);
$assert($choice['sign'] === $name && count($choice['warnings']) === 1 && str_contains($choice['warnings'][0], 'expires on '.gmdate('Y-m-d', $soon['notAfter'])) && str_contains($choice['warnings'][0], 'valid for one year'), 'a certificate expiring within 30 days is announced with its date');
$identityFails(static fn () => InstallerIdentity::choose($name, [$soon], $soon['notAfter'] + 1, false), 'expired on '.gmdate('Y-m-d', $soon['notAfter']), 'renew the Developer ID Installer certificate');
$identityFails(static fn () => InstallerIdentity::choose($name, [$self], $self['notAfter'] + 1, true), 'expired on');

// Nothing named so.
$identityFails(static fn () => InstallerIdentity::choose('Developer ID Installer: Nobody (ZZZZZZZZZZ)', $all, $now, false), "no certificate in the keychain search list is named or hashed 'Developer ID Installer: Nobody (ZZZZZZZZZZ)'");
$identityFails(static fn () => InstallerIdentity::choose('Developer ID Installer: Example Corp', $all, $now, false), 'no certificate');

// After the build: the chain pkgutil prints.
$pkgutil = static fn (string $name): string => (string) file_get_contents("{$identityFixtures}/pkgutil-{$name}.txt");
$chain = InstallerIdentity::chain($pkgutil('g2'));
$assert(array_column($chain, 'name') === [$name, 'Developer ID Certification Authority', 'Apple Root CA'], 'the chain entries are read in order');
$assert($chain[1]['sha256'] === InstallerIdentity::G2_SHA256 && $chain[2]['sha256'] === 'b0b1730ecbc7ff4505142c49f1295e6eda6bcaed7e2c68c5be91b5a11001f024', 'fingerprints spread over two lines are joined');
$assert(InstallerIdentity::checkSignature('Example.pkg', $pkgutil('g2'), false) === [], 'a G2 chain with a timestamp passes');
$identityFails(static fn () => InstallerIdentity::checkSignature('Example.pkg', $pkgutil('previous'), false), 'Example.pkg is signed through the previous Developer ID Certification Authority, which expires on 2027-02-01', InstallerIdentity::NOTICE);
$identityFails(static fn () => InstallerIdentity::checkSignature('Example.pkg', $pkgutil('selfsigned'), false), "is not signed through the Developer ID Certification Authority G2 (chain: {$name})");
$warnings = InstallerIdentity::checkSignature('Example.pkg', $pkgutil('selfsigned'), true);
$assert(count($warnings) === 2 && str_contains($warnings[0], 'PAM_MACOS_INSTALLER_ALLOW_PREVIOUS_CA is set') && $warnings[1] === 'pkgutil shows no trusted timestamp for Example.pkg', 'with the escape variable a test chain is a warning, as is the missing timestamp');
$identityFails(static fn () => InstallerIdentity::checkSignature('Example.pkg', $pkgutil('unsigned'), true), 'shows no certificate chain for Example.pkg: the package is not signed');
// The G2 authority found anywhere in the chain counts; colon-separated hex too.
$colons = "Certificate Chain:\n 1. Leaf\n    SHA256 Fingerprint: ".implode(':', str_split(strtoupper(InstallerIdentity::G2_SHA256), 2))."\nSigned with a trusted timestamp on: x\n";
$assert(InstallerIdentity::checkSignature('a.pkg', $colons, false) === [], 'a fingerprint on the same line, with colons, is read');
