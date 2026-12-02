<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Updates;

use Pam\Desktop\Tooling\Application;
use Pam\Desktop\Tooling\Json\Json;
use Pam\Desktop\Tooling\Json\JsonObject;
use Pam\Desktop\Tooling\Manifest;
use Pam\Desktop\Tooling\Support\Path;
use Pam\Desktop\Tooling\Support\Rust;
use Pam\Desktop\Tooling\Support\ToolingError;

/**
 * `update-key` and `publish-update`: the Ed25519 key that signs updates and
 * the signed feed of a release. The feed is the one the host verifies: the
 * compact JSON of the release, in field order, is the signed message.
 *
 * Signing uses libsodium (`ext-sodium`, or `paragonie/sodium_compat` where
 * PHP lacks it); Ed25519 signatures are deterministic, so a feed signed here
 * is the same bytes the native tooling wrote.
 */
final class UpdateFeed
{
    public const FEED_VERSION = 1;
    public const USAGE_KEY = 'usage: pam-desktop update-key --output <private-key-file>';
    private const PLATFORMS = ['linux' => 1, 'windows' => 2, 'macos' => 3];
    private const KINDS = ['portable' => 1, 'installer' => 2];

    /**
     * Creates an Ed25519 seed file (mode 0600) and returns the public key.
     * The private key is never printed.
     *
     * @throws ToolingError
     */
    public static function generateKey(string $path): string
    {
        self::requireSodium();
        if (file_exists($path)) {
            throw new ToolingError("update private key {$path} already exists");
        }
        $parent = Path::parent($path);
        $parent = ($parent === null || $parent === '') ? '.' : $parent;
        if (!is_dir($parent)) {
            throw new ToolingError("update private key directory does not exist: {$parent}");
        }
        $seed = random_bytes(32);
        $keys = sodium_crypto_sign_seed_keypair($seed);
        $previous = umask(0077);
        $file = @fopen($path, 'xb');
        umask($previous);
        if ($file === false) {
            throw new ToolingError("cannot create update private key {$path}: ".Rust::lastError());
        }
        $written = fwrite($file, bin2hex($seed)."\n");
        $synced = $written !== false && fflush($file) && (!function_exists('fsync') || fsync($file));
        fclose($file);
        if (!$synced) {
            throw new ToolingError('cannot persist the update private key: '.Rust::lastError());
        }
        return bin2hex(sodium_crypto_sign_publickey($keys));
    }

    /**
     * The options of `publish-update`.
     *
     * @param list<string> $arguments
     * @return array{key: string, output: string, channel: string, publishedAt: string, notesUrl: ?string, artifacts: list<array{platform: int, architecture: string, kind: int, path: string, url: string}>, expiresInDays: ?int, force: bool}
     * @throws ToolingError
     */
    public static function parse(array $arguments): array
    {
        $values = ['key' => null, 'output' => null, 'channel' => null, 'publishedAt' => null, 'notesUrl' => null, 'expiresInDays' => null];
        $artifacts = [];
        $force = false;
        $text = static fn (?string $value): ?string => ($value !== null && preg_match('//u', $value) === 1) ? $value : null;
        $setOnce = static function (string $field, mixed $value, string $option, string $expected) use (&$values): void {
            if ($value === null) {
                throw new ToolingError("{$option} requires {$expected}");
            }
            if ($values[$field] !== null) {
                throw new ToolingError("{$option} may only be specified once");
            }
            $values[$field] = $value;
        };
        for ($index = 0; $index < count($arguments); $index++) {
            $argument = $arguments[$index];
            $next = static function () use ($arguments, &$index): ?string {
                return $arguments[++$index] ?? null;
            };
            if (preg_match('//u', $argument) !== 1) {
                throw new ToolingError('publish-update options must be valid UTF-8');
            }
            switch ($argument) {
                case '--key':
                    $setOnce('key', $next(), '--key', 'a private key file');
                    break;
                case '--output':
                case '-o':
                    $setOnce('output', $next(), '--output', 'a feed path');
                    break;
                case '--channel':
                    $setOnce('channel', $text($next()), '--channel', 'a value');
                    break;
                case '--published-at':
                    $setOnce('publishedAt', $text($next()), '--published-at', 'an RFC 3339 timestamp');
                    break;
                case '--notes-url':
                    $setOnce('notesUrl', $text($next()), '--notes-url', 'an HTTPS URL');
                    break;
                case '--artifact':
                    $value = $next();
                    if ($value === null) {
                        throw new ToolingError('--artifact requires a target tuple');
                    }
                    $artifacts[] = self::parseArtifact($value);
                    break;
                case '--expires-in':
                    $days = $text($next());
                    $days = ($days !== null && preg_match('/^\+?[0-9]+$/D', $days) === 1 && ltrim(ltrim($days, '+'), '0') !== '' && strlen(ltrim(ltrim($days, '+'), '0')) <= 3 && (int) ltrim($days, '+') <= 366) ? (int) ltrim($days, '+') : null;
                    $setOnce('expiresInDays', $days, '--expires-in', 'a number of days from 1 to 366');
                    break;
                case '--force':
                    $force = true;
                    break;
                default:
                    throw new ToolingError('unknown publish-update option '.Rust::debug($argument));
            }
        }
        if ($artifacts === []) {
            throw new ToolingError('publish-update requires at least one --artifact tuple');
        }
        return [
            'key' => self::stringValue($values['key']) ?? throw new ToolingError('--key is required'),
            'output' => self::stringValue($values['output']) ?? throw new ToolingError('--output is required'),
            'channel' => self::stringValue($values['channel']) ?? 'stable',
            'publishedAt' => self::stringValue($values['publishedAt']) ?? throw new ToolingError('--published-at is required'),
            'notesUrl' => self::stringValue($values['notesUrl']),
            'artifacts' => $artifacts,
            'expiresInDays' => is_int($values['expiresInDays']) ? $values['expiresInDays'] : null,
            'force' => $force,
        ];
    }

    /**
     * `platform,architecture,kind,path,url`.
     *
     * @return array{platform: int, architecture: string, kind: int, path: string, url: string}
     * @throws ToolingError
     */
    private static function parseArtifact(string $value): array
    {
        if (preg_match('//u', $value) !== 1) {
            throw new ToolingError('artifact tuple must be valid UTF-8');
        }
        $fields = explode(',', $value, 5);
        if (count($fields) !== 5 || in_array('', $fields, true)) {
            throw new ToolingError('artifact tuple must be platform,architecture,kind,path,url (kind: portable or installer)');
        }
        $platform = self::PLATFORMS[$fields[0]] ?? throw new ToolingError('unknown update artifact platform '.Rust::debug($fields[0]));
        $kind = $fields[2] === 'native' ? 2 : (self::KINDS[$fields[2]] ?? throw new ToolingError('unknown update artifact kind '.Rust::debug($fields[2])));
        return ['platform' => $platform, 'architecture' => $fields[1], 'kind' => $kind, 'path' => $fields[3], 'url' => $fields[4]];
    }

    /**
     * Builds and signs the feed of the application's current version.
     *
     * @param array{key: string, output: string, channel: string, publishedAt: string, notesUrl: ?string, artifacts: list<array{platform: int, architecture: string, kind: int, path: string, url: string}>, expiresInDays: ?int, force: bool} $options
     * @throws ToolingError
     */
    public static function publish(Application $application, array $options): string
    {
        $secret = self::readSigningKey($options['key']);
        $publicKey = bin2hex(sodium_crypto_sign_publickey_from_secretkey($secret));
        if ($application->updates !== null && $application->updates['publicKey'] !== $publicKey) {
            throw new ToolingError('the update signing key does not match updates.publicKey of the application');
        }
        $artifacts = [];
        foreach ($options['artifacts'] as $input) {
            try {
                $path = Path::canonicalize($input['path']);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot resolve artifact {$input['path']}: {$error->getMessage()}");
            }
            if (!is_file($path)) {
                throw new ToolingError("update artifact is not a file: {$path}");
            }
            [$bytes, $sha256] = self::hashFile($path);
            $artifacts[] = JsonObject::struct([
                'platform' => $input['platform'],
                'architecture' => $input['architecture'],
                'kind' => $input['kind'],
                'url' => $input['url'],
                'bytes' => $bytes,
                'sha256' => $sha256,
            ]);
        }
        $release = JsonObject::struct([
            'schemaVersion' => self::FEED_VERSION,
            'applicationId' => $application->identifier,
            'channel' => $options['channel'],
            'version' => $application->version,
            'publishedAt' => $options['publishedAt'],
        ]);
        if ($options['notesUrl'] !== null) {
            $release->set('notesUrl', $options['notesUrl']);
        }
        $release->set('artifacts', $artifacts);
        if ($options['expiresInDays'] !== null) {
            $release->set('expiresAtUnix', time() + $options['expiresInDays'] * 24 * 60 * 60);
        }
        self::validate($release);
        $signature = bin2hex(sodium_crypto_sign_detached(Json::encode($release, null), $secret));
        $encoded = Json::encode(JsonObject::struct(['release' => $release, 'signature' => $signature]))."\n";
        self::atomicWrite($options['output'], $encoded, $options['force']);
        return $options['output'];
    }

    private static function stringValue(mixed $value): ?string
    {
        return is_string($value) ? $value : null;
    }

    /** @throws ToolingError */
    private static function validate(JsonObject $release): void
    {
        $text = static fn (string $key): string => self::stringValue($release->get($key)) ?? '';
        Manifest::validateIdentifier($text('applicationId'));
        Manifest::validateChannel($text('channel'), 'update channel');
        Manifest::validateVersion($text('version'));
        Manifest::validateText($text('publishedAt'), 'update publication timestamp', 64, false);
        if ($release->has('notesUrl')) {
            Manifest::validateUpdateUrl($text('notesUrl'), 'update notes URL');
        }
        if ($release->get('expiresAtUnix') === 0) {
            throw new ToolingError('update feed expiry must be a positive Unix time');
        }
        $targets = [];
        $names = array_flip(self::PLATFORMS);
        $kinds = array_flip(self::KINDS);
        foreach ((array) $release->get('artifacts') as $artifact) {
            if (!$artifact instanceof JsonObject) {
                continue;
            }
            $architecture = self::stringValue($artifact->get('architecture')) ?? '';
            Manifest::validateChannel($architecture, 'update architecture');
            Manifest::validateUpdateUrl(self::stringValue($artifact->get('url')) ?? '', 'update artifact URL');
            if ($artifact->get('bytes') === 0) {
                throw new ToolingError('update artifact size must be greater than zero');
            }
            Manifest::validateLowerHex(self::stringValue($artifact->get('sha256')) ?? '', 64, 'update artifact SHA-256');
            $platform = $artifact->get('platform');
            $platform = is_int($platform) ? $platform : 0;
            $kind = $artifact->get('kind');
            $kind = is_int($kind) ? $kind : 0;
            $target = "{$platform}\0{$architecture}\0{$kind}";
            if (isset($targets[$target])) {
                throw new ToolingError(sprintf(
                    'update artifact target %s/%s (%s) is duplicated',
                    $names[$platform] ?? '',
                    $architecture,
                    $kinds[$kind] ?? '',
                ));
            }
            $targets[$target] = true;
        }
    }

    /**
     * Byte length and lowercase hexadecimal SHA-256 of a file.
     *
     * @return array{int, string}
     * @throws ToolingError
     */
    public static function hashFile(string $path): array
    {
        $context = hash_init('sha256');
        $file = is_dir($path) ? false : @fopen($path, 'rb');
        if ($file === false) {
            throw new ToolingError("cannot open {$path}: ".(is_dir($path) ? Rust::osError(21) : Rust::lastError()));
        }
        $bytes = 0;
        while (!feof($file)) {
            $chunk = fread($file, 131072);
            if ($chunk === false) {
                fclose($file);
                throw new ToolingError("cannot hash {$path}: ".Rust::lastError());
            }
            $bytes += strlen($chunk);
            hash_update($context, $chunk);
        }
        fclose($file);
        return [$bytes, hash_final($context)];
    }

    /**
     * The secret key of the seed file, which only its owner may read.
     *
     * @return non-empty-string
     * @throws ToolingError
     */
    private static function readSigningKey(string $path): string
    {
        self::requireSodium();
        if (!file_exists($path)) {
            throw new ToolingError("cannot inspect update private key {$path}: ".Rust::osError(2));
        }
        if (!is_file($path)) {
            throw new ToolingError("update private key is not a file: {$path}");
        }
        $mode = @fileperms($path);
        if (DIRECTORY_SEPARATOR === '/' && $mode !== false && ($mode & 0o077) !== 0) {
            throw new ToolingError('update private key permissions are too broad; use owner-only mode 0600');
        }
        $source = @file_get_contents($path);
        if ($source === false) {
            throw new ToolingError('cannot read the update private key: '.Rust::lastError());
        }
        if (preg_match('//u', $source) !== 1) {
            throw new ToolingError('cannot read the update private key: stream did not contain valid UTF-8');
        }
        $seed = Rust::trim($source);
        if (strlen($seed) !== 64) {
            throw new ToolingError('The update private key has an invalid length.');
        }
        if (preg_match('/^[0-9a-f]{64}$/D', $seed) !== 1) {
            throw new ToolingError('The update private key is not lowercase hexadecimal.');
        }
        $seed = hex2bin($seed);
        if ($seed === false || $seed === '') {
            throw new ToolingError('The update private key is not lowercase hexadecimal.');
        }
        return sodium_crypto_sign_secretkey(sodium_crypto_sign_seed_keypair($seed));
    }

    /** @throws ToolingError */
    private static function atomicWrite(string $path, string $contents, bool $force): void
    {
        if (file_exists($path) && !$force) {
            throw new ToolingError("update feed {$path} already exists; pass --force to replace it");
        }
        $parent = Path::parent($path);
        $parent = ($parent === null || $parent === '') ? '.' : $parent;
        if (!is_dir($parent)) {
            throw new ToolingError("update feed directory does not exist: {$parent}");
        }
        $entropy = bin2hex(random_bytes(8));
        $temporary = Path::join($parent, ".pam-feed-{$entropy}");
        if (@file_put_contents($temporary, $contents) === false) {
            throw new ToolingError('cannot write the update feed staging file: '.Rust::lastError());
        }
        if (!file_exists($path) || DIRECTORY_SEPARATOR === '/') {
            if (!@rename($temporary, $path)) {
                throw new ToolingError('cannot publish the update feed atomically: '.Rust::lastError());
            }
            return;
        }
        // Windows does not rename over an existing file.
        $backup = Path::join($parent, ".pam-feed-backup-{$entropy}");
        if (!@rename($path, $backup)) {
            throw new ToolingError('cannot stage the existing update feed: '.Rust::lastError());
        }
        if (!@rename($temporary, $path)) {
            $error = Rust::lastError();
            if (@rename($backup, $path)) {
                throw new ToolingError("cannot publish the update feed; rollback succeeded: {$error}");
            }
            throw new ToolingError("cannot publish the update feed ({$error}) and rollback failed (".Rust::lastError().')');
        }
        if (!@unlink($backup)) {
            throw new ToolingError('feed published but the old copy could not be removed: '.Rust::lastError());
        }
    }

    /** @throws ToolingError */
    private static function requireSodium(): void
    {
        if (!function_exists('sodium_crypto_sign_detached')) {
            throw new ToolingError('signing updates needs PHP with the sodium extension, or `composer require paragonie/sodium_compat`');
        }
    }
}
