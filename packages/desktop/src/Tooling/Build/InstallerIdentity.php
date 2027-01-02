<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Build;

use Pam\Desktop\Tooling\Support\Process;
use Pam\Desktop\Tooling\Support\ToolingError;

/**
 * The Developer ID Installer certificate of a signed `.pkg`.
 *
 * From 2027-02-01, macOS stops installing `.pkg` files signed with a
 * certificate of the previous "Developer ID Certification Authority" (the
 * one with OU "Apple Certification Authority", which itself expires that
 * day); only certificates of the G2 authority keep installing. Both
 * authorities have the same common name, and a team can hold an old and a
 * new certificate with the same name, so the name alone does not say which
 * one `pkgbuild` would take. Before the build the certificate is read from
 * the keychain (issuer and expiry) and, when several carry the name, the G2
 * one is chosen by its SHA-1 hash; after the build `pkgutil --check-signature`
 * must show the G2 authority in the package's chain.
 */
final class InstallerIdentity
{
    public const NOTICE = 'https://developer.apple.com/news/?id=w4atic4c';
    public const DEADLINE = '2027-02-01';
    /** Accepts an installer certificate of another authority, with a warning (internal packages). */
    public const ALLOW_VARIABLE = 'PAM_MACOS_INSTALLER_ALLOW_PREVIOUS_CA';
    public const AUTHORITY = 'Developer ID Certification Authority';
    /** SHA-256 of https://www.apple.com/certificateauthority/DeveloperIDG2CA.cer (valid to 2031-09-17). */
    public const G2_SHA256 = 'f16cd3c54c7f83cea4bf1a3e6a0819c8aaa8e4a1528fd144715f350643d2df3a';
    /** SHA-256 of https://www.apple.com/certificateauthority/DeveloperIDCA.cer (expires 2027-02-01). */
    public const PREVIOUS_SHA256 = '7afc9d01a62f03a2de9637936d4afe68090d2de18d03f29c88cfb0b1ba63587f';
    /** How to name the certificate when PAM_MACOS_INSTALLER_IDENTITY names none or several. */
    public const HINT = "use the certificate's full Common Name or its SHA-1 (`security find-identity -v -p basic`)";
    /** G2 certificates are valid for one year: warn this long before the expiry. */
    public const EXPIRY_WARNING_SECONDS = 30 * 86400;

    /**
     * The certificates of `security find-certificate -a -p` (concatenated PEM).
     *
     * @return list<array{sha1: string, name: string, issuerName: string, issuerUnit: string, notAfter: int}>
     * @throws ToolingError
     */
    public static function certificates(string $pem): array
    {
        if (!function_exists('openssl_x509_parse')) {
            throw new ToolingError("signed PKG builds read the installer certificate with PHP's openssl extension, which this PHP lacks");
        }
        preg_match_all('/-----BEGIN CERTIFICATE-----\s+([A-Za-z0-9+\/=\s]+?)-----END CERTIFICATE-----/', $pem, $blocks);
        $certificates = [];
        foreach ($blocks[1] as $base64) {
            $der = base64_decode(preg_replace('/\s+/', '', $base64) ?? '', true);
            if ($der === false || $der === '') {
                continue;
            }
            $parsed = openssl_x509_parse("-----BEGIN CERTIFICATE-----\n".chunk_split(base64_encode($der), 64, "\n")."-----END CERTIFICATE-----\n");
            if (!is_array($parsed)) {
                continue;
            }
            $certificates[] = [
                'sha1' => strtoupper(sha1($der)),
                'name' => self::field($parsed['subject'] ?? null, 'CN'),
                'issuerName' => self::field($parsed['issuer'] ?? null, 'CN'),
                'issuerUnit' => self::field($parsed['issuer'] ?? null, 'OU'),
                'notAfter' => is_int($parsed['validTo_time_t'] ?? null) ? $parsed['validTo_time_t'] : 0,
            ];
        }
        return $certificates;
    }

    /**
     * Picks the certificate `identity` names and returns what to pass to
     * `pkgbuild --sign`: always the SHA-1 hash of the chosen certificate, so
     * `pkgbuild` signs with the one checked here.
     *
     * The identity is a SHA-1 hash (spaces and colons allowed) or a name, as
     * `pkgbuild --sign` takes it: the full common name or a part of it, in
     * any case. A full name wins; otherwise the part must belong to a single
     * name (an installer name when it also matches other certificates, such
     * as the "Developer ID Application" one of the same team). Several
     * certificates with that name are an old and a renewed one: the G2 one
     * valid the longest is chosen.
     *
     * @param list<array{sha1: string, name: string, issuerName: string, issuerUnit: string, notAfter: int}> $certificates
     * @return array{sign: string, warnings: list<string>}
     * @throws ToolingError
     */
    public static function choose(string $identity, array $certificates, int $now, bool $allowOther): array
    {
        $hash = strtoupper(str_replace([' ', ':'], '', $identity));
        $matches = [];
        if (preg_match('/^[0-9A-F]{40}$/', $hash) === 1) {
            foreach ($certificates as $certificate) {
                if ($certificate['sha1'] === $hash) {
                    $matches[$certificate['sha1']] = $certificate;
                }
            }
        } else {
            $matches = self::named($identity, $certificates);
        }
        if ($matches === []) {
            throw new ToolingError("PAM_MACOS_INSTALLER_IDENTITY: no certificate in the keychain search list is named or hashed '{$identity}'; ".self::HINT);
        }
        $current = array_values(array_filter($matches, static fn (array $certificate): bool => self::isG2($certificate) && $certificate['notAfter'] > $now));
        usort($current, static fn (array $left, array $right): int => $right['notAfter'] <=> $left['notAfter']);
        $warnings = [];
        if ($current !== []) {
            $chosen = $current[0];
            if (count($matches) > 1) {
                $warnings[] = count($matches)." certificates are named '{$chosen['name']}'; signing with the G2 one, SHA-1 {$chosen['sha1']}, valid until ".gmdate('Y-m-d', $chosen['notAfter']);
            }
        } elseif ($allowOther) {
            $valid = array_values(array_filter($matches, static fn (array $certificate): bool => $certificate['notAfter'] > $now));
            if ($valid === []) {
                throw new ToolingError("the installer certificate '{$identity}' expired on ".gmdate('Y-m-d', max(array_column($matches, 'notAfter'))));
            }
            $chosen = $valid[0];
            $warnings[] = "the installer certificate '{$identity}' (SHA-1 {$chosen['sha1']}) is not issued by the ".self::AUTHORITY.' G2: macOS will not install the package from '.self::DEADLINE.'; '.self::ALLOW_VARIABLE.' is set, so the build goes on';
        } else {
            $expired = array_values(array_filter($matches, static fn (array $certificate): bool => self::isG2($certificate)));
            if ($expired !== []) {
                throw new ToolingError("the installer certificate '{$identity}' expired on ".gmdate('Y-m-d', max(array_column($expired, 'notAfter'))).'; renew the Developer ID Installer certificate in your Apple Developer account');
            }
            $issuer = reset($matches);
            $from = $issuer['issuerName'] === '' ? 'an unknown authority' : "'{$issuer['issuerName']}'".($issuer['issuerUnit'] === '' ? '' : " (OU '{$issuer['issuerUnit']}')");
            throw new ToolingError(
                "the installer certificate '{$identity}' is issued by {$from}, not by the ".self::AUTHORITY.' G2: from '.self::DEADLINE
                .' macOS no longer installs packages signed with it ('.self::NOTICE.'). Create a Developer ID Installer certificate (it comes from the G2 authority) and sign with it; set '
                .self::ALLOW_VARIABLE.'=1 to build anyway, for packages that are not distributed'
            );
        }
        if ($chosen['notAfter'] - $now < self::EXPIRY_WARNING_SECONDS) {
            $warnings[] = "the installer certificate '{$identity}' expires on ".gmdate('Y-m-d', $chosen['notAfter']).'; Developer ID certificates of the G2 authority are valid for one year, renew it before then';
        }
        return ['sign' => $chosen['sha1'], 'warnings' => $warnings];
    }

    /**
     * The certificates a name designates: those with that full common name
     * (in any case), else those whose name contains it, when that is a single
     * name (or a single installer name).
     *
     * @param list<array{sha1: string, name: string, issuerName: string, issuerUnit: string, notAfter: int}> $certificates
     * @return array<string, array{sha1: string, name: string, issuerName: string, issuerUnit: string, notAfter: int}>
     * @throws ToolingError
     */
    private static function named(string $identity, array $certificates): array
    {
        $needle = self::folded($identity);
        if ($needle === '') {
            return [];
        }
        $full = [];
        $partial = [];
        foreach ($certificates as $certificate) {
            $name = self::folded($certificate['name']);
            if ($name === $needle) {
                $full[$certificate['sha1']] = $certificate;
            } elseif ($name !== '' && str_contains($name, $needle)) {
                $partial[$certificate['sha1']] = $certificate;
            }
        }
        if ($full !== []) {
            return $full;
        }
        $names = array_unique(array_column($partial, 'name'));
        if (count($names) > 1) {
            $installers = array_filter($partial, static fn (array $certificate): bool => str_contains(self::folded($certificate['name']), 'installer'));
            if (count(array_unique(array_column($installers, 'name'))) === 1) {
                return $installers;
            }
            $candidates = array_map(static fn (array $certificate): string => "'{$certificate['name']}' (SHA-1 {$certificate['sha1']})", array_values($partial));
            throw new ToolingError("PAM_MACOS_INSTALLER_IDENTITY: '{$identity}' is part of more than one certificate name: ".implode(', ', $candidates).'; '.self::HINT);
        }
        return $partial;
    }

    private static function folded(string $text): string
    {
        return function_exists('mb_strtolower') ? mb_strtolower($text, 'UTF-8') : strtolower($text);
    }

    /**
     * Checks the chain `pkgutil --check-signature` prints for a package and
     * returns the warnings.
     *
     * @return list<string>
     * @throws ToolingError
     */
    public static function checkSignature(string $path, string $output, bool $allowOther): array
    {
        $chain = self::chain($output);
        if ($chain === []) {
            throw new ToolingError("pkgutil --check-signature shows no certificate chain for {$path}: the package is not signed");
        }
        $fingerprints = array_column($chain, 'sha256');
        $warnings = [];
        if (!in_array(self::G2_SHA256, $fingerprints, true)) {
            $problem = in_array(self::PREVIOUS_SHA256, $fingerprints, true)
                ? 'is signed through the previous '.self::AUTHORITY.', which expires on '.self::DEADLINE.': macOS will not install it from that day'
                : 'is not signed through the '.self::AUTHORITY.' G2 (chain: '.implode(' < ', array_column($chain, 'name')).'): macOS will not install it from '.self::DEADLINE;
            if (!$allowOther) {
                throw new ToolingError("{$path} {$problem} (".self::NOTICE.')');
            }
            $warnings[] = "{$path} {$problem}; ".self::ALLOW_VARIABLE.' is set';
        }
        if (preg_match('/^\s*Signed with a trusted timestamp on:/m', $output) !== 1) {
            $warnings[] = "pkgutil shows no trusted timestamp for {$path}";
        }
        return $warnings;
    }

    /**
     * Resolves PAM_MACOS_INSTALLER_IDENTITY through the keychain and prints
     * the warnings; returns the value for `pkgbuild --sign`.
     *
     * @throws ToolingError
     */
    public static function resolve(string $identity): string
    {
        $result = Process::output(['security', 'find-certificate', '-a', '-p']);
        if (!Process::success($result)) {
            throw new ToolingError('security find-certificate failed with status '.Process::describe($result).': '.trim($result['stderr']));
        }
        $choice = self::choose($identity, self::certificates($result['stdout']), time(), self::allowOther());
        foreach ($choice['warnings'] as $warning) {
            fwrite(STDERR, "warning: {$warning}\n");
        }
        return $choice['sign'];
    }

    /** @throws ToolingError */
    public static function verifyPackage(string $path): void
    {
        $result = Process::output(['pkgutil', '--check-signature', $path]);
        // pkgutil exits 1 for a chain it does not trust (a test certificate):
        // the chain it printed decides.
        foreach (self::checkSignature($path, $result['stdout'], self::allowOther()) as $warning) {
            fwrite(STDERR, "warning: {$warning}\n");
        }
    }

    public static function allowOther(): bool
    {
        return getenv(self::ALLOW_VARIABLE) === '1';
    }

    /**
     * The entries of "Certificate Chain:", leaf first, with their SHA-256
     * fingerprints in lowercase hex.
     *
     * @return list<array{name: string, sha256: string}>
     */
    public static function chain(string $output): array
    {
        $chain = [];
        $name = null;
        $sha256 = '';
        $inChain = false;
        $inFingerprint = false;
        foreach (preg_split('/\R/', $output) ?: [] as $line) {
            if (preg_match('/^\s*Certificate Chain:\s*$/', $line) === 1) {
                $inChain = true;
                continue;
            }
            if (!$inChain) {
                continue;
            }
            if (preg_match('/^\s*(\d+)\.\s+(.+?)\s*$/', $line, $entry) === 1) {
                if ($name !== null) {
                    $chain[] = ['name' => $name, 'sha256' => $sha256];
                }
                $name = $entry[2];
                $sha256 = '';
                $inFingerprint = false;
            } elseif ($name !== null && preg_match('/^\s*SHA256 Fingerprint:\s*(.*)$/', $line, $rest) === 1) {
                $inFingerprint = true;
                $sha256 .= self::hex($rest[1]);
            } elseif ($inFingerprint && preg_match('/^\s*(?:[0-9A-Fa-f]{2}[\s:]*)+$/', $line) === 1) {
                $sha256 .= self::hex($line);
            } else {
                $inFingerprint = false;
            }
        }
        if ($name !== null) {
            $chain[] = ['name' => $name, 'sha256' => $sha256];
        }
        return $chain;
    }

    /** @param array{issuerName: string, issuerUnit: string} $certificate */
    private static function isG2(array $certificate): bool
    {
        return $certificate['issuerName'] === self::AUTHORITY && $certificate['issuerUnit'] === 'G2';
    }

    private static function hex(string $text): string
    {
        return strtolower(preg_replace('/[^0-9A-Fa-f]/', '', $text) ?? '');
    }

    private static function field(mixed $name, string $key): string
    {
        if (!is_array($name)) {
            return '';
        }
        $value = $name[$key] ?? '';
        if (is_array($value)) {
            $value = $value[0] ?? '';
        }
        return is_string($value) ? $value : '';
    }
}
